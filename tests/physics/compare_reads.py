"""Compare two frozen builds using the CPU and Direct snapshot request load.

Each native process performs two setup solves, eight warmup solves and
--samples measured solves per backend and size. Query cost includes a digest
of positions, rotations and velocities. Cross-build comparisons require that
every digest, step number and publication sequence match within each backend.
"""
import argparse
import csv
import json
import math
from pathlib import Path
import statistics as st
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "performance"))
from paired import check, digest, measure, paired, schedule

CASES = {"a": "before", "b": "after"}
SIZES = (1, 65, 1025, 4097)
TIMES = ("step_us", "solve_us", "read_us", "physics_us", "assembly_us", "query_us",
         "reuse_us", "concurrent_us", "reader_us")
WARMUP = 8


def fingerprints(paths):
    def libraries(exe):
        return {p.name: digest(p) for p in exe.parent.glob("*.dll")}
    before, after = [Path(paths[k]) for k in CASES]
    shared = libraries(before)
    check({"PhysX_64.dll", "PhysXCommon_64.dll", "PhysXFoundation_64.dll", "PhysXCooking_64.dll"} <= set(shared)
          and libraries(after) == shared, "Missing or changed PhysX libraries")
    old, new = digest(before), digest(after)
    check(old != new, "Use distinct frozen builds for A and B")
    return {"before": old, "after": new, "libraries": shared}


def runs(index, output):
    for group, order in schedule(index["blocks"], ["aa", "ab", "bb", "ba"]):
        for i, case in enumerate(order):
            name = f"{group}-{i}{case}"
            path = Path(index["output"]) / name / "samples.csv"
            args = [index["paths"][case], "--csv", str(path), "--samples", str(index["samples"])]
            yield group, order, case, args, output / name


def read_rows(folder, args):
    saved = json.loads((folder / "run.json").read_text(encoding="utf8"))
    check(saved["argv"] == args, f"Arguments changed in {folder.name}")
    log = (folder / "stdout.log").read_text(encoding="utf8").splitlines()
    check(len(log) == 2 and log[0].startswith("device=") and " validation=0 " in log[0] and
          log[1] == "PASS snapshot requests", f"Unexpected native status in {folder.name}")
    state, times = snapshot_rows(folder, int(args[-1]))
    return {"device": log[0], "states": state}, times


def snapshot_rows(folder, count):
    with (folder / "samples.csv").open(encoding="utf8", newline="") as stream:
        data = csv.DictReader(stream)
        check(data.fieldnames == ["backend", "bodies", "index", "tick", "sequence", "digest", *TIMES],
              "Unrecognized sample format or diagnostic instrumentation")
        rows = list(data)
    check(len(rows) == count * 2 * len(SIZES), "Missing or duplicated load")
    state, times = [], {}
    for mode in ("cpu", "direct"):
        for size in SIZES:
            batch = {name: [] for name in TIMES}
            times[f"{mode}-{size}"] = batch
            for i in range(WARMUP, WARMUP + count):
                row = rows[len(state)]
                actual = (row["backend"], int(row["bodies"]), int(row["index"]), int(row["tick"]),
                          int(row["sequence"]))
                check(actual == (mode, size, i, i + 3, i + 4), f"Load changed in {folder.name}")
                state.append([*actual, int(row["digest"])])
                for name in TIMES:
                    value = float(row[name])
                    check(math.isfinite(value) and value >= 0, f"Invalid {name} in {folder.name}")
                    batch[name].append(value)
                check(abs(batch["step_us"][-1] - batch["physics_us"][-1] - batch["assembly_us"][-1]) < .002
                      and abs(batch["physics_us"][-1] - batch["solve_us"][-1] - batch["read_us"][-1]) < .002,
                      f"Inconsistent solver accounting in {folder.name}")
    return state, times


def stats(batch):
    out = {}
    for name, values in batch.items():
        ordered = sorted(values)
        out[name + "_p50"] = st.median(ordered)
        for pct in (95, 99):
            out[f"{name}_p{pct}"] = ordered[math.ceil(pct * len(ordered) / 100) - 1]
        out[name + "_max"] = max(ordered)
    out["step_over_120"] = sum(v > 1e6 / 120 for v in batch["step_us"])
    return out


def report(output):
    index = json.loads((output / "manifest.json").read_text(encoding="utf8"))
    check(index["fingerprints"] == json.loads((output / "verified.json").read_text(encoding="utf8")),
          "Unverified executable or library fingerprints")
    check(index["warmup"] == WARMUP and 0 < index["samples"] <= 64, "Invalid workload length")
    first, records, pooled = None, {}, {}
    for group, order, case, args, folder in runs(index, output):
        observed, values = read_rows(folder, args)
        if first is None:
            first = observed
        check(observed == first, f"Device or physical state changed in {folder.name}")
        for load, sample in values.items():
            measured = stats(sample)
            records.setdefault(load, []).append({"pair": group, "order": order, "case": case, **measured})
            pool = pooled.setdefault(load, {}).setdefault(case, {k: [] for k in TIMES})
            for k, sequence in sample.items():
                pool[k].extend(sequence)
    runs_count = len(next(iter(records.values())))
    summary = {**first, "processes": runs_count, "timed": len(first["states"]) * runs_count, "loads": {}}
    for load, batch in records.items():
        keys = [k for k in batch[0] if k not in ('pair', 'order', 'case')]
        _, values, differences, orders = paired(batch, keys, CASES)
        controls = {case: {k: st.median(abs(x[k] - y[k]) for x, y in zip(batch[::2], batch[1::2])
                                          if x["order"] == case * 2) for k in keys} for case in CASES}
        summary["loads"][load] = {"runs": values, "differences": differences, "orders": orders,
                                  "controls_abs": controls, "pooled": {case: stats(values) for case, values
                                                                       in pooled[load].items()}}
        print(load, "paired median us", {k: round(differences["ab"][k + "_p50"]["median"], 3) for k in TIMES})
    (output / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf8")
    print(summary["processes"], "processes", summary["timed"], "measured steps")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--output", required=True, type=Path)
    p.add_argument("--before", type=Path)
    p.add_argument("--after", type=Path)
    p.add_argument("--blocks", type=int, default=6)
    p.add_argument("--samples", type=int, default=32)
    p.add_argument("--verify", action="store_true", help="Recompute from an existing result without a GPU")
    o = p.parse_args()
    output = o.output.resolve()
    if o.verify:
        if o.before or o.after:
            p.error("Verification uses archived arguments and data, only specify --output")
    else:
        if not (o.before and o.after and 0 < o.samples <= 64):
            p.error("Specify --before and --after and choose 1..64 samples")
        paths = {"a": str(o.before.resolve()), "b": str(o.after.resolve())}
        manifest = {"output": str(output), "paths": paths, "fingerprints": fingerprints(paths),
                    "blocks": o.blocks, "warmup": WARMUP, "samples": o.samples}
        measure(output, manifest, runs(manifest, output), lambda: fingerprints(paths))
    report(output)


if __name__ == "__main__":
    main()
