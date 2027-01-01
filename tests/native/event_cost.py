"""Measure pulse delivery without a renderer. All arms validate the same marks."""
import argparse
import csv
import json
from math import ceil
from pathlib import Path
from statistics import median
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT/"tests/performance"))
from paired import check, digest, paired


def analyze(path):
    with path.open() as stream:
        rows = list(csv.DictReader(stream))
    check(len(rows) == 4*16*4, "Incomplete dispatch groups")
    metrics = ["ns", "block_p95", "block_max"]
    groups = {}
    for i, n in enumerate((0, 1, 64, 4096)):
        group = rows[i*64:(i+1)*64]
        pairs = []
        steps = 960 if n == 4096 else 16384
        for k in range(16):
            arms = group[k*4:k*4+4]
            check({row["arm"] for row in arms} == set("AaBC"), "Missing dispatch arm")
            for row in arms:
                blocks = [int(value) for value in row["window_ns"].split()]
                check(len(blocks)*32 == steps and min(blocks) > 0 and sum(blocks) == int(row["ns"]),
                      "Missing 32-dispatch timing blocks")
                check(int(row["rows"]) == n and int(row["round"]) == k and int(row["steps"]) == steps and
                      int(row["events"]) == n*steps and int(row["warmup"]) == 16 and not int(row["allocations"]),
                      "Different inputs or allocations")
                copied = int(row["copied"])
                check(int(row["checksum"]) == (n*steps if row["arm"] in "BC" else 0) and
                      copied == (36*n*steps if row["arm"] == "C" else 0), "Pulse or copy count mismatch")
                row["copied_rate"] = copied / int(row["ns"])  # logical bytes per ns over complete dispatches
                row["ns"] = sum(blocks)/steps
                row["block_p95"] = sorted(blocks)[ceil(.95*len(blocks))-1]/32
                row["block_max"] = max(blocks)/32
            for names in ("Aa", "AB", "AC", "BC"):
                pair = [r for r in arms if r["arm"] in names]
                order = "".join(r["arm"] for r in pair)
                for r in pair:
                    pairs.append(dict(case=r["arm"], pair=f"{k}-{names}", order=order,
                                      **{m: r[m] for m in metrics}))
        _, _, changes, directions = paired(pairs, metrics, "AaBC")
        check(len(directions) == 8 and all(v["ns"]["n"] == 8 for v in directions.values()),
              "Unbalanced pair order")
        arms = {}
        for arm in "AaBC":
            samples = [r for r in group if r["arm"] == arm]
            check(len({r["reserved"] for r in samples}) == 1, "Variable working storage")
            arms[arm] = {m: median(r[m] for r in samples) for m in metrics+["copied_rate"]}
            arms[arm].update(reserved=int(samples[0]["reserved"]), copied=int(samples[0]["copied"])//steps)
        check(arms["A"]["reserved"] == arms["a"]["reserved"] < arms["C"]["reserved"] < arms["B"]["reserved"],
              "Wrong event storage tiers")
        groups[str(n)] = dict(steps=steps, arms=arms, paired=changes, directions=directions)
    return groups


def run(args):
    build, folder = args.build.resolve(), args.out.resolve()
    exe = build/"bin/studio_native_events.exe"
    modules = [build/f"native/studio_{suffix}.dll" for suffix in ("event_source", "native_relay", "native_aggregate")]
    fingerprints = lambda: {path.name: digest(path) for path in [exe, *modules]}
    before = fingerprints()
    if not args.verify:
        check(not folder.exists(), "Expected new output directory")
        proc = subprocess.run([exe, *modules, folder], check=True, cwd=ROOT, timeout=75, stdout=subprocess.PIPE)
        (folder/"program.log").write_bytes(proc.stdout)
    check(before == fingerprints(), "Changed executable or module")
    stats = analyze(folder/"samples.csv")
    result = dict(source=before, raw=digest(folder/"samples.csv"), stats=stats, rounds=16, window=32, warmup=16,
                  arms=dict(A="unobserved", a="unobserved", B="pulse", C="retained + pulse"))
    output = folder/"summary.json"
    if not args.verify:
        output.write_text(json.dumps(result, indent=2, allow_nan=False), encoding="utf8")
    check(json.loads(output.read_bytes()) == result, "Mismatched timing artifact")
    for n, case in stats.items():
        print(n, "rows", {k: round(v["ns"], 2) for k, v in case["arms"].items()},
              "paired ns", {k: round(v["ns"]["median"], 2) for k, v in case["paired"].items()})


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--verify", action="store_true")
    run(parser.parse_args())
