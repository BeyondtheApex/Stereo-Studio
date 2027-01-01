"""Alternate the identical release cost test before/after the event handoff change."""
import argparse
import csv
from hashlib import sha256
import json
from pathlib import Path
from statistics import median
import subprocess


def check(cond, why):
    if not cond:
        raise ValueError(why)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def parse(path, after):
    records = {}
    with path.open() as f:
        for row in csv.DictReader(f):
            n, readers, sparse = [int(row[k]) for k in ("rows", "consumers", "sparse")]
            method = row["method"]
            key = f"{n}/{readers}/{sparse}/{method}"
            check(key not in records, "Duplicate case")
            check(not int(row["allocations"]), "Heap allocation after warmup")
            check(int(row["samples"]) == 21, "Missing timing samples")
            expected = n*36 if readers and (method == "world" or (not after and method == "producer")) else 0
            check(int(row["copied_bytes"]) == expected, f"Wrong bytes {key}")
            check(0 <= float(row["median_ns"]) <= float(row["p95_ns"]), f"Invalid timing {key}")
            records[key] = row
    check(len(records) == 200, "Unexpected study size")
    for n in (0, 1, 64, 1024, 4096):
        for readers in (0, 1, 8, 32):
            for sparse in (0, 1):
                group = [records[f"{n}/{readers}/{sparse}/{method}"] for method in
                         ("direct", "entt_batch", "entt_row", "world", "producer")]
                check(len({r["checksum"] for r in group}) == 1, "Different events")
    return records


def run(p):
    exes = dict(a=p.before.resolve(), b=p.after.resolve())
    fingerprints = {key: digest(exe) for key, exe in exes.items()}
    check(fingerprints["a"] != fingerprints["b"], "Expected different implementations")
    if not p.replay:
        p.out.mkdir(parents=True)
    runs, evidence = [], {}
    for i, order in enumerate(("abba", "baab", "baab", "abba")):
        for j, name in enumerate(order):
            path = p.out/f"{i}-{j}-{name}.csv"
            if not p.replay:
                with path.open("wb") as f:
                    subprocess.run([exes[name]], stdout=f, check=True, timeout=60)
            evidence[path.name] = digest(path)
            runs.append((name, parse(path, name == "b")))
    check({key: digest(exe) for key, exe in exes.items()} == fingerprints, "Changed binaries")
    stats = {}
    for key in sorted(runs[0][1]):
        points = [(name, rows[key]) for name, rows in runs]
        check(len({(r["steps"], r["samples"], r["checksum"]) for _, r in points}) == 1, "Mismatched inputs")
        row = stats[key] = {}
        for name in exes:
            series = [r for tag, r in points if tag == name]
            row[name] = {k: median(float(s[k]) for s in series)
                         for k in ("median_ns", "p95_ns", "copied_bytes", "payload_budget")}
        paired = []
        for (name, a), (_, b) in zip(points[::2], points[1::2], strict=True):
            paired.append((float(b["median_ns"])-float(a["median_ns"]))*(1 if name == "a" else -1))
        row["change_ns"] = median(paired)
        row["mad_ns"] = median(abs(x-row["change_ns"]) for x in paired)
    proof = dict(exes=fingerprints, inputs=evidence, stats=stats)
    file = p.out/"summary.json"
    if not p.replay:
        file.write_text(json.dumps(proof, indent=2, allow_nan=False), encoding="utf8")
    check(json.loads(file.read_bytes()) == proof, "Replayed costs differ")
    print("Verified", len(runs), "runs of", len(stats), "cases with matched inputs")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for k in ("before", "after", "out"):
        parser.add_argument("--"+k, required=True, type=Path)
    parser.add_argument("--replay", action="store_true")
    run(parser.parse_args())
