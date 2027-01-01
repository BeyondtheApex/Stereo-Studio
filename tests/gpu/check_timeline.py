"""Validate the signal/wait trace independently of wall-clock performance."""
import argparse
import csv
import json
import math
import os
from pathlib import Path
import subprocess
import tempfile
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from bench import check_gpu_interval
FRAMES = 9


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def exercise(folder, player, node, *, dump=None, without_solver=False):
    env = dict(os.environ, STUDIO_SUBMISSION_TRACE="1", VK_LAYER_VALIDATE_SYNC="1")
    program = folder / "buffers.ir.json"
    subprocess.run([node, ROOT / "authoring/build.mjs", ROOT / "tests/compute/buffers.ts",
                    "--out", program], cwd=ROOT, env=env, check=True, timeout=60)
    modes = {
        "compute": ["--program", program, "--readback", folder / "results"],
        "scene": ["--size", "448x252", "--shadow", "256", "--fps", "90", "--rate", "120",
                  "--workers", "4", "--parallel-frame", "--interpolate-physics",
                  "--prewarm-frames", "--shot", folder / "scene.png"],
    }
    if without_solver:
        scene = folder / "visual.ir.json"
        subprocess.run([node, ROOT / "authoring/build.mjs", ROOT / "tests/runtime/Visual.ts",
                        "--out", scene], cwd=ROOT, env=env, check=True, timeout=60)
        modes["scene"].extend(["--program", scene])
    for mode, args in modes.items():
        cmd = [player, "--headless", "--frames", str(FRAMES), "--validate", "--profile",
               "--metrics", folder / (mode + ".csv"), *args]
        settings = dump(folder / mode, env) if dump else env
        result = subprocess.run(cmd, env=settings, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
        (folder / (mode + ".log")).write_bytes(result.stdout)
        if without_solver and mode == "scene" and result.returncode == 0:
            check(b"physics=inactive" in result.stdout and b"physics steps=0 " in result.stdout,
                  "Excluded build reported solver traffic")
        check(result.returncode == 0, f"{mode} exited 0x{result.returncode & 0xffffffff:08x}\n" +
              result.stdout.decode(errors="replace")[-2400:])


def host_rows(text, *names):
    for line in text.splitlines():
        kind, _, fields = line.partition(" ")
        if kind in names:
            yield kind, dict(pair.split("=", 1) for pair in fields.split() if "=" in pair)


def desktop(native):
    env = dict(os.environ, STUDIO_SUBMISSION_TRACE="1", VK_LAYER_VALIDATE_SYNC="1")
    with tempfile.TemporaryDirectory() as tmp:
        cmd = [native, native.parent, "--desktop", Path(tmp) / "input.jsonl"]
        result = subprocess.run(cmd, cwd=tmp, env=env, timeout=80, text=True,
                                capture_output=True, errors="replace")
        print(result.stdout, result.stderr, sep="\n", end="")
        result.check_returncode()
    check("desktop frames=17 steps=14 releases=6" in result.stdout, "Desktop workload changed")
    check_cold_window(result.stdout)
    print(json.dumps(inspect_window(result.stdout)))


def check_cold_window(output):
    first=min(int(row["submit_ns"]) for _,row in host_rows(output,"gpu_submit"))
    check(all(int(row["begin_ns"])>=first for _,row in host_rows(output,"gpu_global")),
          "New swapchain drained the device before any rendering queue work")


def confirm_presentations(output, waits):
    modes=[r for _,r in host_rows(output,"gpu_wsi")]
    check(len(modes)==1 and modes[0]["present_fences"]=="1" and
          modes[0]["extension"] in ("VK_KHR_swapchain_maintenance1","VK_EXT_swapchain_maintenance1"),
          "Presentation completion was not enabled")
    pending=confirmed=0
    proof=False
    for kind,row in host_rows(output,"gpu_driver","gpu_wsi_retire","gpu_global"):
        if kind=="gpu_driver":
            check(not proof,"Missing receipt following presentation wait")
            pending+=int(row["site"]=="vkQueuePresentKHR")
            if row["site"]=="vkWaitForFences":
                check(pending and row["result"]=="0","Unmatched presentation wait")
                proof=True
        elif kind=="gpu_global":
            check(not pending and not proof,"Drained before retiring presentation ownership")
        else:
            count=int(row["count"])
            check(proof and 0<count<=pending and row["result"]=="0","Invalid WSI return")
            pending-=count
            confirmed+=1
            proof=False
    check(not pending and not proof and waits==confirmed and waits>0,"Unproven WSI references")


def inspect_window(output, *, prior=False):
    sequence, queues = [], set()
    acquire = present = lock = 0
    waits=[]
    for kind, row in host_rows(output, "gpu_driver", "gpu_submit"):
        queues.add(row["queue"])
        if kind == "gpu_submit":
            if row["source"] == "render":
                check((row["waits"], row["signals"], row["result"]) == ("1", "2", "0"),
                      "Incorrect desktop wait or signal count")
                sequence.append("render")
            continue
        site = row["site"]
        start, locked, end = (int(row[x]) for x in ("begin_ns", "locked_ns", "end_ns"))
        check(0 < start <= end and row["has_result"] == "1" and int(row["result"]) >= 0,
              f"Bad window interval at {site}")
        if site == "vkAcquireNextImageKHR":
            check(not locked, "Acquire holds the queue lock")
            acquire += end - start
        elif site == "vkQueuePresentKHR":
            check(start <= locked <= end, "Present missing queue ownership")
            lock += locked - start
            present += end - locked
        elif site=="vkWaitForFences" and not prior:
            check(not locked and row["result"]=="0","Bad presentation fence wait")
            waits.append(end-start)
            continue
        else:
            raise AssertionError(f"Unexpected window operation {site}")
        sequence.append(site)
    order = ["vkAcquireNextImageKHR", "render", "vkQueuePresentKHR"]
    check(len(queues) == 1 and sequence == order * 17, f"Unexpected window boundaries {sequence}")
    report=dict(frames=17, acquire_ns=acquire, present_ns=present, lock_ns=lock)
    if not prior:
        confirm_presentations(output,len(waits))
        drains=[r for _,r in host_rows(output,"gpu_global")]
        last=max(int(r["return_ns"]) for _,r in host_rows(output,"gpu_submit"))
        check(len(drains)==1 and int(drains[0]["begin_ns"])>=last,"Desktop drained before teardown")
        report.update(fenceBatches=len(waits),retired=17,wait_ns=sum(waits))
    return report


def inspect(folder, mode):
    text = (folder / (mode + ".log")).read_text(encoding="utf8")
    check("Vulkan errors=0 warnings=0" in text, "Expected a validated player")
    events = {name: [] for name in ("gpu_submit", "gpu_wait", "gpu_ticks", "gpu_global")}
    for kind, row in host_rows(text, *events):
        events[kind].append(row)
    submits = events["gpu_submit"]
    check(submits and len({x["queue"] for x in submits}) == 1, "Expected one rendering queue")
    check([int(x["point"]) for x in submits] == list(range(1, len(submits) + 1)),
          "Gap or duplicate in submission order")
    for row in submits:
        times = [int(row[key]) for key in ("record_ns", "submit_ns", "locked_ns", "return_ns")]
        check(0 < times[0] <= times[1] <= times[2] <= times[3], "Recording or lock interval")
        check(row["result"] == "0" and row["signals"] == "1" and row["waits"] == "0",
              "Unexpected queue dependency in the headless fixture")
    source = "render" if mode == "scene" else "compute"
    work = [x for x in submits if x["source"] == source]
    points = [int(x["point"]) for x in work]
    check(len(work) == FRAMES and [int(x["slot"]) for x in work] == [i % 3 for i in range(FRAMES)],
          "Three-slot playback changed")
    waits = events["gpu_wait"]
    wait_points = [int(x["point"]) for x in waits]
    check(len(wait_points) == len(set(wait_points)), "A completed point required a second host wait")
    check(all(row["result"] == "0" and int(row["begin_ns"]) <= int(row["end_ns"])
              for row in waits), "Unexpected failed wait")
    check(wait_points[-FRAMES:] == points, "Host did not retire the chosen slots in order")
    if mode == "scene":
        start, end = text.split("asset_load_ms=")
        stats = dict(v.split("=",1) for v in end.splitlines()[0].split() if "=" in v)
        batches = [int(x["point"]) for _,x in host_rows(start, "gpu_submit") if x["source"]=="immediate"]
        actual = [int(x["point"]) for _,x in host_rows(start, "gpu_wait")]
        copies = sum(int(stats[k+"_copies"]) for k in ("buffer","image"))
        count = sum(int(stats[k+"_submits"]) for k in ("buffer","image"))
        check(0 < count < copies and len(batches) == count and actual == batches,
              "Asset transfers did not retire once per batch")
        peak = int(stats["staging_peak_bytes"])
        check(0 < peak <= max(int(stats["staging_largest_bytes"]), int(stats["staging_budget_bytes"]))
              and int(stats["staging_peak_allocated"]) >= peak, "Unbounded asset staging")
        warm = [int(x["point"]) for x in submits if x["source"] == "prime"]
        check(len(warm) == 3 and set(wait_points).intersection(warm) == {warm[-1]},
              "Prewarm waited more than once")
    else:
        check(len(submits) == FRAMES, "Extra queue submissions for standalone compute")
    check(all(int(x["begin_ns"]) >= int(work[-1]["return_ns"]) for x in events["gpu_global"]),
          "Headless playback used a device-wide drain")
    stamps = events["gpu_ticks"]
    check([int(x["point"]) for x in stamps] == points, "Missing or misplaced GPU timestamps")
    with (folder / (mode + ".csv")).open(encoding="utf8") as stream:
        rows = list(csv.DictReader(stream))
    check(len(rows) == FRAMES, "Incomplete engine metrics")
    for i, (batch, stamp, row) in enumerate(zip(work, stamps, rows)):
        bits = int(stamp["bits"])
        check(int(row["frame"]) == i and 0 < bits <= 64, "Invalid timestamps or frames")
        if mode == "scene":
            check_gpu_interval(i, row)
        version = row["version"] if mode == "scene" else row["frame"]
        check(batch["version"] == version and stamp["queue"] == batch["queue"], "Stale producer")
        ticks = (int(stamp["last"]) - int(stamp["first"])) & ((1 << bits) - 1)
        elapsed = ticks * float(stamp["period_ns"]) * 1e-6
        check(math.isclose(elapsed, float(row["gpu_ms"]), rel_tol=1e-4, abs_tol=1e-5),
              f"GPU interval mismatch at point {points[i]}")
    return dict(submits=len(submits), waits=len(waits), points=points,
                global_waits=len(events["gpu_global"]), gpu_samples=len(stamps))


def main():
    parser = argparse.ArgumentParser()
    modes = parser.add_mutually_exclusive_group(required=True)
    modes.add_argument("--player", type=Path)
    modes.add_argument("--desktop", type=Path)
    parser.add_argument("--node", default="node")
    parser.add_argument("--without-solver", action="store_true")
    modes.add_argument("--inspect", type=Path)
    args = parser.parse_args()
    if args.desktop:
        return desktop(args.desktop.resolve(strict=True))
    with tempfile.TemporaryDirectory() as temp:
        folder = args.inspect or Path(temp)
        if args.player:
            exercise(folder, args.player.resolve(), args.node, without_solver=args.without_solver)
        print(json.dumps({mode: inspect(folder, mode) for mode in ("compute", "scene")}))


if __name__ == "__main__":
    main()
