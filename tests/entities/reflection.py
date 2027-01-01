"""Measure generated and reflected native assignments on the same tracked properties."""
import argparse
import json
import math
from pathlib import Path
import statistics
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import workloads as w

MODES = ("direct", "prepared", "lookup")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("check", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--inputs", type=Path, required=True)
    parser.add_argument("--rounds", type=int, default=7)
    parser.add_argument("--repeats", type=int, default=96)
    parser.add_argument("--cases", nargs="+", default=("cast", "cast-16", "directed"))
    args = parser.parse_args()
    check, output, source = args.check.resolve(), args.output.resolve(), args.inputs.resolve()
    w.require(not output.is_relative_to(source), "inputs are read only")
    w.require(args.rounds > 0 and 0 < args.repeats <= 4096 and args.repeats % 6 == 0,
              "use a positive multiple of six repetitions")
    manifest = w.validate(source)
    w.require(set(args.cases) <= set(manifest["cases"]) and len(set(args.cases)) == len(args.cases),
              "invalid or duplicate workload")
    output.mkdir(parents=True)
    report = {"exe": w.sha(check), "source": w.sha(source / "workload.json"), "runs": []}
    for cycle in range(args.rounds):
        for case in args.cases[::1 if cycle % 2 == 0 else -1]:
            path = source / manifest["cases"][case]["path"]
            command = [str(check), str(path), str(args.repeats)]
            proc = subprocess.run(command, cwd=ROOT, capture_output=True, timeout=90, encoding="utf8")
            record = output / f"{cycle:02}-{case}.txt"
            record.write_text(proc.stdout + proc.stderr, encoding="utf8")
            proc.check_returncode()
            data = json.loads(proc.stdout.splitlines()[-1])
            w.require(data["mutation_detected"] and data["input"] == path.name and 1 < data["distinct"] <= data["registered"],
                      "not a multi-property workload")
            summary = {key: value for key, value in data.items() if key not in MODES}
            summary.update({"case": case, "cycle": cycle, "command": command, "sha": w.sha(path)})
            for mode in MODES:
                items = data[mode]
                w.require(len(items) == args.repeats and all(math.isfinite(v) and v > 0 for v in items),
                          "invalid write timings")
                summary[mode] = {"p50": statistics.median(items), "p95": sorted(items)[math.ceil(.95*len(items))-1]}
            report["runs"].append(summary)
    w.require(report["exe"] == w.sha(check) and w.validate(source) == manifest, "inputs changed")
    result = report["median_ns_per_write"] = {}
    for case in args.cases:
        runs = [r for r in report["runs"] if r["case"] == case]
        w.require(len({r["hash"] for r in runs}) == 1, "output drift")
        result[case] = {m: {p: statistics.median(r[m][p] for r in runs) for p in ("p50", "p95")}
                        for m in MODES}
        print(case, runs[0]["distinct"], runs[0]["writes"], result[case], flush=True)
    (output / "summary.json").write_text(json.dumps(report, indent=2), encoding="utf8")


if __name__ == "__main__":
    main()
