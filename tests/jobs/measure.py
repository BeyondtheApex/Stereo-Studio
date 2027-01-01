"""Measure the character scheduler separately and inside locked full-frame replays.

Collect diagnostics and validation in separate invocations. Same timer, asset
and command parameters on both sides of each comparison. No post-hoc filtering.
"""
from __future__ import annotations

import argparse
import csv
from collections import defaultdict
import json
from pathlib import Path
import statistics
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import workloads as w
from bench import distribution


def report(path, data):
    with path.open("x", encoding="utf-8") as fd:
        json.dump(data, fd, indent=2, allow_nan=False)


def invoke(directory, label, cmd):
    with (directory / f"{label}.log").open("x", encoding="utf-8") as log:
        subprocess.run(cmd, check=True, cwd=ROOT, stderr=subprocess.STDOUT,
                       stdout=log, timeout=600)


def aggregate(groups, ticks):
    w.require(set(groups) == {"serial", "enki"}, "missing backend")
    left = groups["serial"]
    right = groups["enki"]
    w.require(set(left) == set(right) and left, "incomplete pair")
    return {
        metric: {
            "serial": statistics.median(r[metric] for r in left.values()),
            "enki": statistics.median(r[metric] for r in right.values()),
            "median_delta": statistics.median(right[i][metric] - left[i][metric] for i in left),
            "deltas": [right[i][metric] - left[i][metric] for i in sorted(left)]}
        for metric in ticks}


def actors(exe: Path, frames: int, source: Path, output: Path):
    cmd = [str(exe), str(source / "assets/characters"), str(frames)]
    invoke(output, "actors", cmd)
    groups = defaultdict(lambda: defaultdict(dict))
    cross = {}
    for line in (output / "actors.log").read_text(encoding="utf-8").splitlines():
        if not line.startswith("model="):
            continue
        row = dict(v.split("=", 1) for v in line.split())
        key = "/".join(row[k] for k in ("model", "sampler", "actors"))
        if "verify" in row:
            w.require(row["verify"] == "PASS", "character check")
            cross[key] = float(row["hybrid_max_mm"])
        else:
            w.require(int(row["frames"]) == frames, "truncated sample")
            bucket = groups[key][row["backend"]]
            index = int(row["trial"])
            w.require(index not in bucket, "duplicate run")
            bucket[index] = {k: int(v) for k, v in row.items() if k.endswith("_ns")}
    w.require(set(cross) == set(groups) and cross, "no coverage")
    summary = {}
    for key, trials in groups.items():
        w.require(set(trials["serial"]) == set(range(4)), "partial timings")
        summary[key] = aggregate(trials, ("p50_ns", "p95_ns", "p99_ns", "max_ns"))
    report(output / "actors.json", {"artifact": w.sha(exe), "command": cmd, "max_mm": cross, "summary": summary})
    for key, metrics in summary.items():
        print(key, "paired p95 ns", metrics["p95_ns"]["median_delta"], flush=True)


def stages(path, skip, parallel):
    """Read stage metrics directly from emitted profile columns. No second stage list."""
    data = defaultdict(list)
    with path.open(encoding="utf-8", newline="") as stream:
        reader = csv.DictReader(stream)
        prefixes = [key.removesuffix("ready_ns") for key in reader.fieldnames
                    if key.startswith("job_") and key.endswith("_ready_ns")]
        w.require(prefixes, "missing job profile")
        for frame, row in enumerate(reader):
            dispatch = int(row["jobs_dispatch_ns"])
            w.require(int(row["jobs_parallel"]) == int(parallel), "wrong scheduler policy")
            if frame >= skip:
                data["dispatch_ns"].append(dispatch)
            for p in prefixes:
                ready, start, end, busy, parts, mask = (int(row[p + key]) for key in
                    ("ready_ns", "start_ns", "end_ns", "busy_ns", "parts", "workers"))
                submission = p.startswith("job_submit_")
                budget = int(row["job_submit_dispatch_ns"]) if submission else dispatch
                workers = bool(int(row["job_submit_parallel"])) if submission else parallel
                w.require(0 <= ready <= start <= end <= budget and busy >= 0,
                          f"invalid timeline {frame} {p}")
                w.require(0 < mask.bit_count() <= parts and (workers or mask == 1),
                          f"invalid partitions or thread mask {frame} {p}")
                if frame >= skip:
                    data[p + "wait_ns"].append(start - ready)
                    data[p + "elapsed_ns"].append(end - start)
                    data[p + "busy_ns"].append(busy)
                    data[p + "participants"].append(mask.bit_count())
    return {key: distribution(values) for key, values in data.items()}


def player(case, spec, settings, exe, source, output, repeat, profile):
    program = source / spec["path"]
    cmd = [sys.executable, "-B", "-X", "utf8", "tools/bench.py", "--studio", str(exe),
           "--pair", "scheduling", "--repeat", str(repeat), "--size", settings["size"],
           "--fps", str(settings["fps"]), "--rate", str(settings["rate"]),
           "--warmup", str(settings["warmup"]), "--prewarm", "--prewarm-frames",
           "--program", str(program), "--frames", str(spec["frames"]), *spec["flags"],
           "--out", str(output / case)]
    if profile:
        cmd.append('--profile')
    invoke(output, case, cmd)
    data = w.read(output / case / "results.json")
    samples = defaultdict(dict)
    jobs = {}
    metrics = ("frame_ms", "pose_stage_ms", "forkjoin_ms", "gpu_ms", "wait_ms")
    for row in data["runs"]:
        w.require(not row["poseDifferences"] and row["programSha256"] == w.sha(program), "input/state drift")
        w.require(row["count"] == spec["frames"] - settings["warmup"], "partial measurement")
        w.require(row["artifacts"][exe.name] == w.sha(exe), "player changed")
        backend = {"serial": "serial", "concurrent": "enki"}[row["label"]]
        bucket = samples[backend]
        w.require(row["run"] not in bucket, "duplicate trial")
        bucket[row["run"]] = {
            f"{k}_{q}": row["timings"][k][q]
            for k in metrics for q in ("p50", "p95", "p99", "worst")}
        bucket[row["run"]]["missed"] = row["missed"]
        if profile:
            name = f'{row["run"]:02}-{row["label"]}'
            jobs[name] = stages(output / case / (name + ".csv"), settings["warmup"], backend == "enki")
    w.require(set(samples["serial"]) == set(range(repeat)), "partial player trials")
    summary = aggregate(samples, samples["serial"][0].keys())
    report(output / (case + ".json"), {"command": cmd, "summary": summary, "profile": jobs})
    print(case, "paired p95 ms", *(f"{k}={summary[f'{k}_p95']['median_delta']:.5f}" for k in metrics), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--inputs", type=Path, required=True)
    parser.add_argument("--player", type=Path)
    parser.add_argument("--actors", type=Path)
    parser.add_argument("--iterations", type=int, default=360)
    parser.add_argument("--repeat", type=int, default=3)
    parser.add_argument("--cases", nargs="+")
    parser.add_argument("--profile", action="store_true", help="run a separate diagnostic with stage counters")
    args = parser.parse_args()
    folder = args.output.resolve()
    source = args.inputs.resolve()
    w.require(not folder.is_relative_to(source), "immutable inputs")
    manifest = w.validate(source)
    w.require(args.player or args.actors, "select a player or actor benchmark")
    w.require(0 < args.iterations <= 100000 and 0 < args.repeat < 100, "invalid counts")
    selected = args.cases or list(manifest["cases"])
    w.require(set(selected) <= set(manifest["cases"]) and len(selected) == len(set(selected)), "invalid cases")
    folder.mkdir(parents=True)
    report(folder / "manifest.json", manifest)
    if args.actors:
        actors(args.actors.resolve(), args.iterations, source, folder)
    if args.player:
        for case in selected:
            player(case, manifest["cases"][case], manifest["settings"], args.player.resolve(),
                   source, folder, args.repeat, args.profile)
    w.require(w.validate(source) == manifest, "inputs changed")


if __name__ == "__main__":
    main()
