"""Compare TypeScript-scheduled camera branches with immediate studio frames.

This is a correctness lane. Per-frame graph diagnostics and synchronization
validation remain enabled. Use compare_frozen.py for native paired timings.
"""
import argparse
import csv
import json
import math
from pathlib import Path
import re
import subprocess
import tempfile

from check_deferred import images, require, run
from compare_deferred import digest

PIXELS = 320 * 180 * 8


def fields(line):
    return {k: int(v) for k, v in re.findall(r"([a-z_]+)=(\d+)(?=\s|$)", line)}


def emitted(log, prefix):
    return [fields(line) for line in log.splitlines() if line.startswith(prefix + " ")]


def read_metrics(path):
    with path.open(encoding="utf-8-sig", newline="") as stream:
        return list(csv.DictReader(stream))


GPU_PARTS = ("skin_ms", "shadow_ms", "surface_ms", "filter_ms", "style_ms", "user_compute_ms",
             "frozen_copy_ms", "frozen_replay_ms", "read_ms", "display_ms")


def check_gpu(rows):
    for i, row in enumerate(rows):
        require(int(row["exposure_taps"]) == 0 and float(row["exposure_gpu_ms"]) == -1, "Unexpected exposure")
        parts = [float(row[k]) for k in GPU_PARTS]
        require(min(parts) >= 0 and abs(sum(parts) - float(row["gpu_ms"])) < .0001,
                f"Invalid GPU timing partition at {i}")


def check_timestamps(rows, log):
    check_gpu(rows)
    covers = {r["frame"]: r for r in emitted(log, "gpu_frozen")}
    stamps = {int(frame): (float(copy), float(replay)) for frame, copy, replay in
              re.findall(r"gpu_frozen_retire frame=(\d+) copy_ms=([\d.]+) replay_ms=([\d.]+)", log)}
    for i, row in enumerate(rows):
        desired = covers.get(i, {}).get("copy_bytes", 0)
        require(int(row["frozen_copy_bytes"]) == desired, f"Frozen transfer at {i}")
        copy, replay = stamps.get(i, (0., 0.))
        require(abs(float(row["frozen_copy_ms"]) - copy) < .000001 and
                abs(float(row["frozen_replay_ms"]) - replay) < .000001, f"Deferred timing at {i}")


def check_budget(log, scheduled, n, stride, exact=False, mixed=False):
    rows = emitted(log, "gpu_outputs")
    require([r["frame"] for r in rows] == list(range(n)), "Extra or missing foreground submissions")
    timed = emitted(log, "gpu_frozen")
    summary = emitted(log, "frozen_camera")
    shots = list(range(0, n, stride))
    if scheduled == "only":
        require(not timed and not summary, "Unrequested camera work")
        for r in rows:
            requested = r["frame"] in shots
            require(r["views"] == 2 + requested and r["batches"] == 1 + requested and
                    r["read_bytes"] == PIXELS * (requested + (r["frame"] + 1 == n)), r)
        return
    stats, = summary
    require(stats["captured"] == stats["drawn"] == len(shots) and
            stats["stages"] == 3 * len(shots) and stats["tail_submissions"] >= 1 and
            all(not stats[k] for k in ("cancelled", "rejected", "pending", "held_bytes", "undelivered")), stats)
    require([r["frame"] for r in timed if r["capture"]] == shots, "Missing or repeated shutter")
    require(all(t["copy_bytes"] > 0 if t["capture"] else t["copy_bytes"] == 0 for t in timed), timed)
    work = [r for r in timed if r["end"] > r["begin"]]
    previous = {i: 0 for i in shots}
    for r in work:
        start = r["source"]
        require(start in previous and r["frame"] > start and r["begin"] == previous[start] and
                r["end"] <= 3 and r["budget_us"] == (25 if scheduled == "progressive" else 0), r)
        previous[start] = r["end"]
    delivered = [r["frame"] for r in work if r["end"] == 3]
    require(stats["tail_submissions"] + len(delivered) == len(shots) and
            stats["tail_read_bytes"] == stats["tail_submissions"] * PIXELS, ("tail", stats, delivered))
    # A mixed presentation also draws the pad and the reconstructed water grid.
    expected = (7 if mixed else 5) * n + (6 if mixed else 4) * len(shots)
    require(sum(r["draws"] for r in rows) + stats["tail_draws"] == expected,
            "Unexpected shadow or camera work")
    for r in rows:
        # A staged read may coincide with the final stereo display grab.
        expected = (r["frame"] in delivered) + (r["frame"] + 1 == n)
        require(r["views"] == 2 and r["batches"] == 1 and r["submissions"] == 1 and
                r["read_bytes"] == expected * PIXELS, r)
    if not exact:
        if scheduled == "progressive":
            require(work and work[0]["begin"] == 0 and work[0]["end"] == 1 and
                    stats["measured"] == len(work) and stats["gpu_us"] > 0, (work, stats))
            # A large indivisible pass incurs debt, which may push a later
            # stage entirely into the end-of-take drain. Never duplicate it.
            debt = {int(frame): (float(ms), int(resume)) for frame, ms, resume in
                    re.findall(r"gpu_frozen_retire frame=(\d+) .*? replay_ms=([\d.]+) resume=(\d+)", log)}
            for i, row in enumerate(work):
                ms, earliest = debt[row["frame"]]
                minimum = math.ceil((ms * 1000 - .001) / row["budget_us"])
                require(earliest >= row["frame"] + minimum, (row, ms, earliest))
                if i:
                    prev = work[i - 1]["frame"]
                    require(row["frame"] >= max(prev + 3, debt[prev][1]), (row, prev, debt))
        else:
            require(all(r["end"] - r["begin"] == 3 for r in work) and stats["measured"] == 0, work)
    print(scheduled, "exact" if exact else "live", stats)


def reference(player, cases, out, exact=False, mixed=False):
    stride, n = (3, 13) if exact else (18, 37)
    baseline = None
    for mode in ("only", "event", "progressive"):
        suffix = "-mixed" if mixed else ("-exact" if exact else "-live")
        root = out / (mode + suffix)
        root.mkdir()
        extra = ["--exact", "--profile"] if exact else ["--interpolate-physics"]
        if mixed:
            extra.extend(["--pad", "--fluid", "--profile"])
        folder = root / "shots"
        command = [player, "--headless", "--validate", "--size", "320x180", "--shadow", 256,
                   "--fps", 90, "--rate", 120, "--pipeline-simulation", "--workers", 4,
                   "--program", cases / f"camera-{mode}.ir.json", "--frames", n,
                   "--capture", folder, "--photo-every", stride, "--metrics", root / "frames.csv",
                   "--shot", root / "display.png", *extra]
        log = run(command, root / "player.log")
        require("Vulkan errors=0 warnings=0" in log and "dropped=0 failed=0 invalid=0" in log, log[-1600:])
        check_budget(log, mode, n, stride, exact, mixed)
        shots = images(folder)
        require(list(shots) == list(range(0, n, stride)), "Exposure order or cadence changed")
        rows = read_metrics(root / "frames.csv")
        check_timestamps(rows, log)
        if mixed:
            require(all(int(r["sim_pinned"]) <= 6 for r in rows), "Frozen task pinned a live publication")
            require(any(int(r["sim_blend_output_bytes"]) and int(r["sim_pinned_pad_bytes"]) and
                        int(r["sim_pinned_fluid_bytes"]) for r in rows), "Missing mixed physics channels")
        state = [(int(r["frame"]), int(r["tick"]), int(r["version"])) for r in rows]
        require(len(state) == n and all(f == i and tick == i * 4 // 3 for i, (f, tick, _) in enumerate(state)),
                "Exposure changed simulation cadence")
        for i, (version, timing, _) in shots.items():
            require(version == state[i][2] and timing["physicsTick"] == state[i][1] and
                    abs(timing["sampleSeconds"] - i / 90) < 1e-7, (mode, i, timing))
        stereo = [digest(root / name) for name in ("display.png", "display-right.png")]
        require(stereo[0] != stereo[1], "Stereo collapsed")
        actual = state, stereo, shots
        if baseline is None:
            baseline = actual
        require(actual == baseline, f"{mode}: camera output, display or simulation changed")


def overload(player, cases, out):
    # More requests than batch and writer capacity. Rejections must retain
    # the correct order even if no GPU readback exists for a missed sample.
    root = out / "saturated"
    root.mkdir()
    n = 18
    log = run([player, "--headless", "--validate", "--size", "320x180", "--shadow", 256,
               "--program", cases / "camera-progressive.ir.json", "--fps", 90, "--rate", 120,
               "--capture", root / "shots", "--workers", 4, "--frames", n, "--photo-every", 1,
               "--disk-mib-s", 1, "--metrics", root / "frames.csv"], root / "player.log")
    stats, = emitted(log, "frozen_camera")
    require("Vulkan errors=0 warnings=0" in log and stats["captured"] + stats["rejected"] == n and
            stats["captured"] == stats["drawn"] + stats["undelivered"] and
            stats["peak_bytes"] <= (256 << 20) and stats["rejected"] > 0 and
            not stats["pending"] and not stats["held_bytes"], stats)
    metrics = read_metrics(root / "frames.csv")
    check_timestamps(metrics, log)
    require(len(metrics) == n, "Encoder stalled simulation")
    manifest, = (root / "shots").rglob("manifest.jsonl")
    cursor = written = 0
    for line in manifest.read_text(encoding="utf8").splitlines():
        row = json.loads(line)
        count = row.get("count", 1)
        require(cursor == row["frame"] == row["index"] and row["version"] == int(metrics[cursor]["version"]), row)
        if row["status"] == "written":
            written += 1
        elif row["status"] == "gaps":
            require(cursor + count - 1 == row["lastFrame"] and count == row["dropped"] and count > 1, row)
        else:
            require(row["status"] == "dropped" and count == 1, row)
        cursor += count
    require(cursor == n and 0 < written <= stats["drawn"], (cursor, written, stats))
    print("saturated", written, "of", n, stats)


def unsupported(player, cases, out):
    ir = json.loads((cases / "camera-event.ir.json").read_text(encoding="utf8"))
    ir["outputs"]["pipelines"][1]["schedule"]["event"] = "unregistered"
    invalid = out / "unregistered.ir.json"
    invalid.write_text(json.dumps(ir), encoding="utf8")
    result = subprocess.run([player, "--headless", "--frames", "1", "--size", "320x180",
                             "--shadow", "256", "--program", invalid], timeout=60,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, encoding="utf8", errors="replace")
    (out / "unregistered.log").write_text(result.stdout, encoding="utf8")
    require(result.returncode and "Unbound scene output event unregistered" in result.stdout, result.stdout[-1200:])


def exercise(player, cases, out):
    reference(player, cases, out)
    reference(player, cases, out, exact=True)
    reference(player, cases, out, mixed=True)
    overload(player, cases, out)
    unsupported(player, cases, out)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--player", type=Path, required=True)
    parser.add_argument("--cases", type=Path, required=True)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    paths = args.player.resolve(), args.cases.resolve()
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
        exercise(*paths, args.output.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="studio-scheduled-") as folder:
            exercise(*paths, Path(folder))
