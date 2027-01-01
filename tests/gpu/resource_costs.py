"""Measure VMA pooling, synchronization or explicit checked buffer migration costs."""
from argparse import ArgumentParser
import csv
import hashlib
import json
import math
from pathlib import Path
import statistics
import subprocess


def percentile(values, q):
    return sorted(values)[max(0, math.ceil(len(values) * q) - 1)]


def run(exe, directory, policy, size, frames, warm, repeat, layers=0, growth=0):
    cmd = [str(exe), policy, str(size), str(frames), str(warm)]
    if layers or growth:
        cmd.append(str(layers or growth))
    process = subprocess.run(cmd, text=True, capture_output=True, timeout=90, check=False)
    prefix = directory / f"{size}-{repeat:02d}-{policy}"
    prefix.with_suffix(".log").write_text(process.stdout + "\n" + process.stderr, encoding="utf-8")
    if process.returncode:
        raise RuntimeError(f"Failed {' '.join(cmd)}, see {prefix}.log")
    lines = process.stdout.splitlines()
    header = next(i for i, line in enumerate(lines) if line.startswith("sample,"))
    stream = lines[header:header + frames + 1]
    rows = list(csv.DictReader(stream))
    if [int(row["sample"]) for row in rows] != list(range(frames)):
        raise ValueError("Missing or reordered samples")
    vma = lines[header + frames + 1].split(",")
    if len(vma) != 5 or vma[0] != "vma":
        raise ValueError("Missing VMA snapshot")
    memory = dict(zip(("blocks", "allocations", "blockBytes", "allocationBytes"), map(int, vma[1:]), strict=True))
    for row in rows:
        row["setup_us"] = float(row.get("manager_us", 0)) + float(row["declare_us"])
        row["cpu_us"] = sum(float(row[key]) for key in ("setup_us", "compile_us", "record_us", "submit_us"))
        if growth:
            row["total_us"] = float(row["initial_us"]) + float(row.get("remaining_us", 0)) + float(row["growth_us"])
    timings = {}
    counters = {}
    for key in rows[0]:
        if key == "sample":
            continue
        if key.endswith("_us"):
            series = [float(row[key]) for row in rows]
            if not all(math.isfinite(x) and x >= 0 for x in series):
                raise ValueError(f"Invalid {key}")
            timings[key] = {f"p{q}": percentile(series, q / 100) for q in (50, 95, 99)}
            timings[key]["worst"] = max(series)
        else:
            values = {int(row[key]) for row in rows}
            if len(values) != 1:
                raise ValueError(f"Unstable {key}")
            counters[key] = values.pop()
    if growth:
        migrated = (size if growth == 1 else size // 2) if policy != "reserve" else 0
        capacity = counters["final_bytes"]
        if (counters["filled_bytes"] != size * 2 or counters["migrated_bytes"] != migrated or
                counters["peak_bytes"] < capacity or capacity < size * 2 or
                counters["initial_bytes"] < (size if policy != "reserve" else size * 2)):
            raise ValueError("Migration workload or physical capacity changed")
    else:
        capacity = counters["capacity"]
        if counters["allocations"] != (0 if policy == "retain" else 4):
            raise ValueError("Physical allocation policy changed")
    if counters["hits"] != 1:
        raise ValueError("Unexpected graph cache miss")
    if memory["allocationBytes"] < capacity or memory["blockBytes"] < memory["allocationBytes"]:
        raise ValueError("Inconsistent physical memory snapshot")
    return dict(policy=policy, repeat=repeat, device=next(x for x in lines if x.startswith("device=")),
                memory=memory, counters=counters, timings=timings)


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--probe", type=Path, required=True)
    parser.add_argument("--reference", type=Path, help="Compare two frozen probes, both retaining resources")
    parser.add_argument("--reference-slot-writes", action="store_true",
                        help="Frozen reference added two prior writes after retiring a slot")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--repeat", type=int, default=4)
    parser.add_argument("--image-layers", type=int, default=0, help="Optional 16x16, five-mip array")
    parser.add_argument("--growth-runs", type=int, default=0,
                        help="Double capacity. 1 initializes all bytes, >1 uses equal runs and holes")
    parser.add_argument("--prepare-growth", action="store_true", help="Compare foreground and worker allocations")
    parser.add_argument("--frames", type=int, default=192)
    parser.add_argument("--warmup", type=int, default=24)
    parser.add_argument("--sizes", type=int, nargs="+", default=[65536, 4194304, 16777216])
    args = parser.parse_args()
    if args.reference_slot_writes and not args.reference:
        parser.error("--reference-slot-writes requires a frozen --reference")
    minimum_warm = 2 if args.image_layers or not args.growth_runs else 1
    if args.repeat < 2 or args.repeat % 2 or args.frames < 1 or args.warmup < minimum_warm:
        parser.error("Use even runs, positive samples and two warm-up frames for reusable storage")
    if len(set(args.sizes)) != len(args.sizes):
        parser.error("Use distinct buffer sizes")
    if (not 0 <= args.growth_runs <= 1024 or args.growth_runs and
            (args.reference or args.image_layers or any(n % (8 * args.growth_runs) for n in args.sizes))):
        parser.error("Use growth mode alone with 1–1024 runs and divisible sizes")
    if args.prepare_growth and not args.growth_runs:
        parser.error("Worker preparation requires --growth-runs")
    exe = args.probe.resolve(strict=True)
    reference = args.reference.resolve(strict=True) if args.reference else None
    args.out.mkdir(parents=True, exist_ok=False)
    if reference:
        policies = ["reference", "candidate"]
        for policy in policies:
            (args.out / policy).mkdir()
    elif args.prepare_growth:
        policies = ["migrate", "prepared"]
    else:
        policies = ["reserve", "migrate"] if args.growth_runs else ["recreate", "retain"]
    report = dict(executable=hashlib.sha256(exe.read_bytes()).hexdigest(),
                  settings=dict(frames=args.frames, warmup=args.warmup, repeat=args.repeat,
                                imageLayers=args.image_layers, growthRuns=args.growth_runs, prepareGrowth=args.prepare_growth, unit="us"), cases={})
    if reference:
        report["reference"] = hashlib.sha256(reference.read_bytes()).hexdigest()
        report["referenceSlotWrites"] = args.reference_slot_writes
    for size in args.sizes:
        runs = []
        for i in range(args.repeat):
            for policy in policies if i % 2 == 0 else reversed(policies):
                result = run(reference if policy == "reference" else exe,
                             args.out / policy if reference else args.out,
                             "retain" if reference else policy, size, args.frames, args.warmup, i, args.image_layers, args.growth_runs)
                result["variant"] = policy
                runs.append(result)
                key = "growth_us" if args.growth_runs else "frame_us"
                print(size, i, policy, key, result["timings"][key], flush=True)
        if args.prepare_growth:
            invariants = {tuple(sorted(r["counters"].items())) + (r["memory"]["allocationBytes"],) for r in runs}
        elif args.growth_runs:
            invariants = {(r["counters"]["filled_bytes"], r["counters"]["final_bytes"],
                           r["memory"]["allocationBytes"], r["counters"]["hits"]) for r in runs}
        elif reference:
            fields = ("capacity", "peak", "hits", "allocations", "reuses")
            invariants = set()
            for run_data in runs:
                counters = run_data["counters"]
                retired = int(args.reference_slot_writes and run_data["variant"] == "reference")
                # A frozen pre-removal plan contained one extra batch and
                # two writes split over four pre-coalescing intervals.
                invariants.add(tuple(counters[k] for k in fields) + (
                    run_data["memory"]["allocationBytes"], counters["batches"] - retired,
                    counters["barriers"] + counters["coalesced"] - 4 * retired))
        else:
            fields = ("capacity", "peak", "hits", "image_barriers", "batches", "barriers", "coalesced")
            invariants = {tuple(r["counters"][k] for k in fields) + (r["memory"]["allocationBytes"],)
                          for r in runs}
        if len(invariants) != 1 or len({r["device"] for r in runs}) != 1:
            raise ValueError("Physical sizes, graph transitions or device differed")
        by_policy = {p: [r for r in runs if r["variant"] == p] for p in policies}
        summary = {}
        for key in runs[0]["timings"]:
            stats = {p: {q: statistics.median(r["timings"][key][q] for r in by_policy[p])
                         for q in ("p50", "p95", "p99")} for p in policies}
            stats["pairedP95delta"] = statistics.median(
                b["timings"][key]["p95"] - a["timings"][key]["p95"]
                for a, b in zip(by_policy[policies[0]], by_policy[policies[1]], strict=True))
            summary[key] = stats
        report["cases"][size] = dict(runs=runs, summary=summary)
    if reference and report["reference"] != hashlib.sha256(reference.read_bytes()).hexdigest():
        raise ValueError("Reference changed during run")
    if report["executable"] != hashlib.sha256(exe.read_bytes()).hexdigest():
        raise ValueError("Probe changed during run")
    (args.out / "results.json").write_text(json.dumps(report, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
