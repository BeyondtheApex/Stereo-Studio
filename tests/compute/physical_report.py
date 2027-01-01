"""Join display wall time to the actual producer without shifting the official window."""
import argparse
from collections import Counter
import csv
import json
from pathlib import Path
import math
from statistics import median

from physical_cost import CONDITIONS, COUNTS, FIELDS, FRAMES, MODES, VISIBILITY, WARMUP, digest, distribution, require


def align(rows, mode):
    # Session::submit joins the producer for frame i+1 when pipelined.
    # Final drain has no next receipt. It still belongs to the frame totals.
    delta = int(mode == "pipeline")
    for index in range(WARMUP, len(rows)-delta):
        current, owner = rows[index], rows[index+delta]
        require(int(owner["frame"]) == int(current["frame"])+delta, "Broken receipt order")
        yield current, owner


def read(directory, key, record):
    source = directory / (key+".csv")
    require(digest(source) == record["csv"], "Changed metrics "+str(source))
    with source.open("r", encoding="utf-8-sig", newline="") as f:
        rows = list(csv.DictReader(f))
    require([int(r["frame"]) for r in rows] == list(range(FRAMES)), "Incomplete trial")
    require(all(math.isfinite(float(r[k])) and float(r[k]) >= 0 for r in rows for k in FIELDS),
            "Invalid duration")
    timed = rows[WARMUP:]
    require(len(timed)==record["samples"] and
            sum(float(r["frame_ms"])>1000/90 for r in timed)==record["over_90hz"] and
            sum(int(r["render_upload_bytes"]) for r in timed)==record["uploads"] and
            sum(int(r["device_steps"]) for r in timed)==record["steps"], "Changed counters")
    require(all(r["host_steps"]==r["render_readback_bytes"]==r["target_pose_reads"]=="0" and
                r["presented"]=="1" for r in rows), "Host transfers or missing frame")
    return rows


def summarize(directories):
    require(len({p.resolve() for p in directories})==len(directories), "Duplicate trials")
    reports = [json.loads((p/"summary.json").read_bytes()) for p in directories]
    reference = reports[0]
    modes = reference["checks"]["modes"]
    require(reference["checks"]["conditions"]==CONDITIONS and modes in (MODES, VISIBILITY),
            "Wrong playback conditions")
    totals = {}
    for folder, report in zip(directories, reports):
        require(report["checks"]==reference["checks"] and report["device"]==reference["device"] and
                report["frames"]==FRAMES and report["warmup"]==WARMUP, "Mismatched trials")
        runs = {r["id"]:r for r in report["runs"]}
        rounds = report["rounds"]
        require(len(runs)==len(report["runs"])==rounds*len(COUNTS)*len(modes), "Missing trial")
        for count in COUNTS:
            for trial in range(rounds):
                reference_frames = None
                for mode in modes:
                    name = f"{count}-{trial}-{mode}"
                    record = runs[name]
                    rows = read(folder, name, record)
                    identity = [(r["tick"],r["sim_steps"],r["device_steps"],r["render_upload_bytes"],
                                 r["version"],r["draws"]) for r in rows]
                    if reference_frames is None:
                        reference_frames = identity
                    require(reference_frames==identity, f"Unequal work in {folder}/{name}")
                    series = totals.setdefault(f"{count}-{mode}", [])
                    series.append(rows)
    result = dict(device=reference["device"], checks=reference["checks"], cases={})
    for name, all_rows in totals.items():
        mode = name.split("-")[1]
        samples = [r for rows in all_rows for r in rows[WARMUP:]]
        durations = {k:distribution([float(r[k]) for r in samples]) for k in FIELDS}
        trials = [distribution([float(r["frame_ms"]) for r in rows[WARMUP:]])["p95"] for rows in all_rows]
        producers = [(cur, own) for rows in all_rows for cur, own in align(rows,mode)]
        missed = [(cur,own) for cur,own in producers if float(cur["frame_ms"])>1000/90]
        shared = ([(cur,own) for cur,own in producers if int(own["frame"])>WARMUP]
                  if modes == MODES else producers)
        slow = [float(cur["frame_ms"]) for cur,own in missed]
        result["cases"][name] = dict(samples=len(samples), durations=durations, trials=trials,
            p95_range=[min(trials), max(trials)], p95_median=median(trials),
            over_90hz=sum(float(r["frame_ms"])>1000/90 for r in samples),
            producer_samples=len(producers), producer_late=len(slow),
            producer_ticks=dict(Counter(own["tick"] for _,own in missed)),
            late_physics_over_90pct=sum(float(own["physics_ms"])>.9*float(cur["frame_ms"])
                                         for cur,own in missed),
            late_max_render_ms=max((float(cur["gpu_ms"]) for cur,_ in missed),default=None),
            common_receipts=len(shared), common_late=sum(float(cur["frame_ms"])>1000/90 for cur,_ in shared),
            common_frame_ms=distribution([float(cur["frame_ms"]) for cur,_ in shared]))
    return result


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("directories", type=Path, nargs="+")
    p.add_argument("--output", type=Path, required=True)
    args = p.parse_args()
    report = summarize(args.directories)
    with args.output.open("x", encoding="utf8") as f:
        f.write(json.dumps(report, indent=2)+"\n")
    for name, case in report["cases"].items():
        print(name, case["over_90hz"], case["producer_ticks"], case["common_late"], case["p95_range"])
