"""Measure structural edits on the same paused Vulkan world and stereo output.

The watcher chooses a frame according to file arrival. Compare each edit's
actual frame and the entire process separately. Use reload.py for the moving
clock, real policy changes, rejection and final moving stereo control.
"""
import argparse
import csv
import json
import math
import os
from pathlib import Path
import re
import shutil
from statistics import median
import subprocess
import sys
import threading

from playback import ROOT, TESTS, require, run

sys.path.insert(0, str(ROOT/"tests/performance"))
from paired import digest, paired, schedule

EDITS = 6
FRAMES = 2560
FLAGS = ["--headless", "--paused", "--watch", "--no-capture", "--profile",
         "--workers", "4", "--parallel-frame", "--size", "1920x1080", "--shadow", "1024",
         "--samples", "4", "--fps", "90", "--rate", "120", "--interpolate-physics",
         "--frames", str(FRAMES)]


def generate(folder, node):
    # Actual GPU-driven geometry. The two physical ports observe the same
    # pose while paused. Neither the kernel nor the bound capacities change.
    programs = []
    for mode in ("presented", "current"):
        spec, ir = folder/(mode+".json"), folder/(mode+".ir.json")
        spec.write_text(json.dumps(dict(rows=65, capacity=65, sample=mode)), encoding="utf8")
        run(node, ROOT/"authoring/build.mjs", TESTS/"physical.ts", "--out", ir, "--asset", "settings="+str(spec))
        run(node, ROOT/"authoring/build.mjs", "--verify", ir)
        programs.append(ir.read_bytes())
    first, second = (json.loads(b) for b in programs)
    a, b = first.pop("compute"), second.pop("compute")
    require(first == second and a != b, "The edit must change only the graph")
    for plan in (a, b):
        for step in plan["steps"]:
            for port in step.get("ports", []):
                publication = port.get("publication")
                if publication and publication["source"] == "physics.rigid.presented":
                    publication["source"] = "physics.rigid"
    require(a == b, "Compute work changed")
    return programs


def signature(player):
    folder = player.parent
    return {"exe": digest(player), "inputs": {p.relative_to(folder).as_posix(): digest(p)
        for p in sorted([*folder.glob("*.dll"), *folder.glob("spv/**/*"), *folder.glob("assets/characters/studio.*")])
        if p.is_file()}}


def fields(line):
    return dict(re.findall(r"(\w+)=([^ ]+)", line.strip()))


def once(player, case, folder, programs, pair, live):
    folder.mkdir()
    log = folder/"stdout.log"
    table = folder/"frames.csv"
    active = folder/"eyes.png"
    def publish(i):
        tmp = live.with_suffix(".next")
        tmp.write_bytes(programs[i % 2])
        tmp.replace(live)

    publish(0)
    command = [str(player), *FLAGS, "--program", str(live), "--metrics", str(table), "--shot", str(active)]
    env = {k: v for k, v in os.environ.items() if k not in
           ("STUDIO_GPU_TRACE", "STUDIO_SUBMISSION_TRACE", "VK_LAYER_VALIDATE_SYNC", "VK_INSTANCE_LAYERS")}
    edits, installs, device, host = [], [], None, None
    with log.open("w", encoding="utf8") as sink, subprocess.Popen(
            command, cwd=ROOT, env=env, text=True, encoding="utf8", errors="replace",
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as proc:
        watchdog = threading.Timer(100, proc.kill)
        watchdog.start()
        try:
            for line in proc.stdout:
                sink.write(line)
                if line.startswith("device="):
                    device = line.strip()
                if line.startswith("start extent="):
                    require("1920x1080x2 shadow=1024 rate=120" in line and "physics=direct" in line, line)
                    publish(1)
                if line.startswith("world_install "):
                    installs.append(fields(line))
                if line.startswith("Kept previous program."):
                    raise AssertionError(line)
                if line.startswith("reload="):
                    report = fields(line)
                    edits.append(report)
                    i = len(edits)
                    require(int(report["reload"]) == i and int(report["epoch"]) == (1+i if case == "A" else 1), line)
                    require(int(report.get("compute", 0)) == (case == "B"), line)
                    if i < EDITS:
                        publish(i+1)
                if line.startswith("host_interval "):
                    host = fields(line)
            require(proc.wait() == 0, str(log))
        except BaseException:
            if proc.poll() is None:
                proc.kill()
            raise
        finally:
            watchdog.cancel()
    trace = log.read_text(encoding="utf8")
    require(len(edits) == EDITS and len(installs) == 1+(EDITS if case == "A" else 0), log)
    require(device and "validation=0" in device and "raster_samples=4 " in trace and
            "Vulkan errors=0 warnings=0" in trace, log)
    require(host and int(host["available"]) and int(host["frames"]) == FRAMES, log)
    cuts = [int(r["frame"]) for r in edits]
    require(cuts == sorted(set(cuts)) and 0 < cuts[0] and cuts[-1] < FRAMES-1, cuts)
    with table.open(encoding="utf-8-sig", newline="") as source:
        rows = list(csv.DictReader(source))
    require(len(rows) == FRAMES, len(rows))
    stable = ("tick", "draws", "filter_draws", "render_upload_bytes", "render_readback_bytes",
              "sim_pinned_bytes", "host_steps", "presented", "px_solve_submits")
    shape = {k: rows[0][k] for k in stable}
    require(shape["tick"] == shape["host_steps"] == shape["render_readback_bytes"] == "0" and
            shape["presented"] == "1" and int(shape["draws"]) > 0, shape)
    epoch = 1
    for i, row in enumerate(rows):
        epoch += int(i in cuts and case == "A")
        require(int(row["frame"]) == i and int(row["version"]) == ((epoch << 40) | i), (i, row["version"]))
        if i != FRAMES-1:
            require(all(row[k] == v for k, v in shape.items()), (i, {k: row[k] for k in stable}, shape))
    eyes = [digest(active), digest(folder/"eyes-right.png")]
    require(eyes[0] != eyes[1], "Invalid stereo control")
    commits = [float(r["commit_ms"]) for r in edits]
    held = [float(rows[i]["frame_ms"]) for i in cuts]
    result = dict(case=case, pair=pair, order=pair.split("-")[-1], device=device, eyes=eyes, workload=shape,
                  commit_ms=median(commits), max_commit_ms=max(commits), edit_frame_ms=median(held),
                  max_edit_frame_ms=max(held), main_cycles=int(host["main_cycles"])/FRAMES,
                  process_cycles=int(host["process_cycles"])/FRAMES,
                  private_growth=int(host["final_private_bytes"])-int(host["initial_private_bytes"]))
    # The last shot is an independent content check and has an extra transfer.
    for key in ("frame_ms", "submit_ms", "prepare_ms", "wait_ms", "gpu_ms", "user_compute_ms"):
        values = [float(row[key]) for row in rows[:-1]]
        result["p95_"+key] = sorted(values)[math.ceil(len(values)*.95)-1]
        result["mean_"+key] = sum(values)/len(values)
    result["artifacts"] = dict(csv=digest(table), log=digest(log))
    record = dict(result=result, command=command, commits=commits, frames=held, cuts=cuts,
                  reports=edits, installs=installs, host=host)
    (folder/"run.json").write_text(json.dumps(record, indent=2)+"\n", encoding="utf8")
    return result


def main():
    p = argparse.ArgumentParser()
    p.add_argument("output", type=Path)
    p.add_argument("--before", required=True, type=Path)
    p.add_argument("--after", required=True, type=Path)
    p.add_argument("--node", default=shutil.which("node"))
    p.add_argument("--blocks", type=int, default=4)
    args = p.parse_args()
    order = list(schedule(args.blocks, ("AA", "AB", "BA")))
    root = args.output.resolve()
    root.mkdir(parents=True)
    players = dict(A=args.before.resolve(strict=True), B=args.after.resolve(strict=True))
    subjects = {case: signature(path) for case, path in players.items()}
    require(subjects["A"]["exe"] != subjects["B"]["exe"] and subjects["A"]["inputs"] and
            subjects["A"]["inputs"] == subjects["B"]["inputs"], "Expected different players with identical assets")
    programs = generate(root, args.node)
    spec = dict(players=subjects, order=order, flags=FLAGS, edits=EDITS, script=digest(Path(__file__)),
                programs={p.name:digest(p) for p in root.glob("*.ir.json")},
                kernels={p.name:digest(p) for p in (root/".studio/compute").glob("*.spv")})
    (root/"subject.json").write_text(json.dumps(spec, indent=2)+"\n", encoding="utf8")
    records = []
    for key, pair in order:
        for i, case in enumerate(pair):
            result = once(players[case], case, root/f"{key}-{i}{case}", programs, key, root/"running.ir.json")
            if records:
                require(all(result[k] == records[0][k] for k in ("eyes", "device", "workload")), "Unmatched runs")
            records.append(result)
            print(key, case, result["commit_ms"], result["edit_frame_ms"], flush=True)
    require(subjects == {k: signature(v) for k, v in players.items()}, "Player or dependencies changed during timing")
    metrics = [k for k, v in records[0].items() if isinstance(v, (int, float))]
    _, cases, differences, orders = paired(records, metrics, players)
    result = dict(cases=cases, differences=differences, orders=orders, runs=records)
    (root/"results.json").write_text(json.dumps(result, indent=2)+"\n", encoding="utf8")
    print(len(records), "processes,", len(records)*EDITS, "edits,", differences["AB"]["commit_ms"])


if __name__ == "__main__":
    main()
