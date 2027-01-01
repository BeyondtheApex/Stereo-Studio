"""Audit per-process host intervals for a verified pair of table schedules."""
import argparse
from pathlib import Path
from statistics import fmean

from compare_tables import ORDERS, SIDES, check_control, compare, digest, dump, load_records, read, require
from measure import interval, timing_samples

FIELDS = ("recordMs", "retireMs", "completeMs", "gpuMs")


def profiles(folder, rows, offset):
    records = []
    trials = read(folder/"measurements.json")["runs"]
    require(len(rows) == len(SIDES)*len(trials), "Incomplete process list")
    for i, trial in enumerate(trials):
        path = folder/"timing"/f"{i:03d}"/"timing.log"
        require(digest(path) == trial["log"], "Raw log changed", path)
        pairs, _ = timing_samples(path.read_text(encoding="utf8", errors="replace"))
        for side in range(len(SIDES)):
            row = rows[i*len(SIDES)+side]
            require(row["case"].startswith(trial["case"]+"/") and row["role"] == trial["role"] and
                    row["turn"] == trial["turn"], "Changed trial identity", path)
            record, complete, gpu = zip(*(pair[3*side:3*side+3] for pair in pairs))
            retire = [end-begin for begin, end in zip(record, complete)]
            require(min(retire) >= 0, "Completion before submit", path)
            values = (record, retire, complete, gpu)
            metrics = {}
            for key, samples in zip(FIELDS, values, strict=True):
                quantiles = interval(samples)
                if key != "retireMs":
                    require(quantiles == row["metrics"][key], "Changed process statistics", path)
                metrics[key] = dict(**quantiles, mean=fmean(samples), total=sum(samples),
                                    minimum=min(samples), maximum=max(samples))
            records.append(dict(row, turn=offset+row["turn"], process=i, log=trial["log"], metrics=metrics))
    return records


def audit(normal, reverse, prepared):
    proof, tail = load_records(reverse, prepared)
    require("reverseOf" in proof, "Expected a reverse schedule")
    first = check_control(normal, prepared, proof)
    rows = profiles(normal, first, 0)+profiles(reverse, tail, len(ORDERS))
    comparisons = compare(rows, FIELDS, measures=("mean", "median", "p95", "p99", "total"))
    return dict(unit="ms", samplesPerSide=65, versions=proof["versions"],
                normal=digest(normal/"measurements.json"), reverse=digest(reverse/"measurements.json"),
                comparisons=comparisons, records=rows)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("normal", "reverse", "plans", "out"):
        parser.add_argument("--"+flag, required=True, type=Path)
    args = parser.parse_args()
    if not __debug__:
        parser.error("Replaying the standard checks requires assertions")
    require(not args.out.exists(), "Choose a new report")
    data = audit(args.normal, args.reverse, args.plans)
    dump(args.out, data)
    print("Per-process mean, candidate delta / A/A' control in microseconds")
    for case, metrics in data["comparisons"].items():
        def paired(field):
            stat = metrics[field+"_mean"]
            return f"{field} {stat['delta']*1000:+.2f}/{stat['control_abs']*1000:.2f} ({stat['faster']})"
        print(case, *(paired(k) for k in FIELDS))
