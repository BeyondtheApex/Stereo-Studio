"""Paired owner costs. Count identical committed ECS batches without GPU or transport waits."""
import argparse
import csv
import json
from pathlib import Path
import subprocess
from statistics import median
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT/"tests/performance"))
from paired import check, digest, paired


def analyze(folder):
    samples = folder/"samples.csv"
    with samples.open() as source:
        rows = list(csv.DictReader(source))
    check(len(rows) == 3*16*4, "Missing owner observations")
    metrics = ["ns_per_frame", "window_p95_ns", "window_max_ns"]
    for row in rows:
        windows = [int(n) for n in row["window_ns"].split()]
        check(len(windows) == 62 and min(windows) > 0 and sum(windows) == int(row["ns"]), "Missing timed blocks")
        # Each sample is the mean over 32 consecutive steps. Nearest-rank p95 over 62 means.
        row["ns_per_frame"] = sum(windows) / int(row["frames"])
        row["window_p95_ns"] = sorted(windows)[58] / 32
        row["window_max_ns"] = max(windows) / 32
    groups = {}
    for i, count in enumerate((0, 1, 8)):
        series = rows[64*i:64*(i+1)]
        docs = json.loads((folder/f"{count}.json").read_bytes())
        check(len(docs["frames"]) == 2048 and len(docs["requests"]) == 2048*count and
              all(f["requests"] == count and f["frame"] == k and f["inputTick"] == 2*k and
                  f["tick"] == 2*k+2 for k, f in enumerate(docs["frames"])), "Different sample counts")
        for j, item in enumerate(docs["requests"]):
            receipt = item["receipt"]
            check(receipt["sequence"] == receipt["ticket"] == j+1 and item["delivered"] == "applied" and
                  receipt["frame"] == j//count and receipt["tick"] == 2*(j//count+1) and
                  item["command"]["value"]["words"][0] == 100+j%count, "Changed command stream")
        pairs = []
        for k in range(16):
            block = series[4*k:4*k+4]
            check(set(r["arm"] for r in block) == set("AaBC"), "Unbalanced owner round")
            for r in block:
                check(int(r["round"]) == k and int(r["count"]) == count and int(r["allocations"]) == 0 and
                      int(r["frames"]) == 1984 and int(r["warmup"]) == 64 and int(r["events"]) == 2048*count and
                      (int(r["reserved"]) > 0) == (r["arm"] in "BC") and int(r["ns"]) > 0, "Wrong cost workload")
            # Compare the same baseline to a second live arm, recording, and offline playback.
            for candidate in "aBC":
                pair = [r for r in block if r["arm"] in ("A", candidate)]
                order = "".join(r["arm"] for r in pair)
                for r in pair:
                    pairs.append(dict(case=r["arm"], pair=f"{k}-{candidate}", order=order,
                                      **{name: r[name] for name in metrics}))
        _, _, changes, directions = paired(pairs, metrics, "AaBC")
        check(all(m["ns_per_frame"]["n"] == 8 for m in directions.values()), "Unbalanced pair order")
        medians = {}
        for arm in "AaBC":
            arms = [r for r in series if r["arm"] == arm]
            medians[arm] = dict(**{name: median(r[name] for r in arms) for name in metrics},
                                reserved_bytes=int(arms[0]["reserved"]))
        groups[str(count)] = dict(arms=medians, paired=changes, directions=directions,
                                  bytes=(folder/f"{count}.json").stat().st_size)
    return groups


def run(args):
    build, folder = args.build.resolve(), args.out.resolve()
    exe = build/"bin/studio_command_tape.exe"
    inputs = [exe, ROOT/"contracts/generated/manifest.json", ROOT/"authoring/studio.ir.json"]
    native = [build/f"native/studio_native_{module}.dll" for module in ("relay", "aggregate", "device")]
    fingerprints = lambda: {p.name: digest(p) for p in (*inputs, *native)}
    before = fingerprints()
    if not args.verify:
        check(not folder.exists(), "Expected a new output folder")
        data = subprocess.run([exe, *native, inputs[-1], folder, "--cost"], check=True,
                              stdout=subprocess.PIPE, cwd=ROOT, timeout=130)
        (folder/"program.log").write_bytes(data.stdout)
    check(before == fingerprints(), "Timing binaries or contracts changed")
    evidence = {name: digest(folder/name) for name in ("samples.csv", "program.log", "0.json", "1.json", "8.json")}
    stats = analyze(folder)
    result = dict(source=before, records=evidence, stats=stats, rounds=16, windows=32, warmup=64,
                  measured_frames=1984, arms={"A": "live", "a": "live", "B": "record", "C": "replay"})
    summary = folder/"summary.json"
    if not args.verify:
        summary.write_text(json.dumps(result, indent=2, allow_nan=False), encoding="utf8")
    check(json.loads(summary.read_bytes()) == result, "Inconsistent timing artifact")
    for count, row in stats.items():
        print(count, "commands per admission",
              {k: round(v["ns_per_frame"], 2) for k, v in row["arms"].items()},
              "paired ns", {k: round(v["ns_per_frame"]["median"], 2) for k, v in row["paired"].items()})


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--verify", action="store_true")
    run(parser.parse_args())
