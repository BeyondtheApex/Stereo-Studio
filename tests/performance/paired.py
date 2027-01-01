"""Repeated fixed-input measurements and order-balanced paired comparisons.

Each caller supplies the cases, workload checks, warmup policy and per-run
statistics. Report differences as the second named case minus the first
regardless of process order. Keep signed controls and directional samples.
"""
import hashlib
import json
import math
import os
import statistics
import subprocess
import time


def check(ok, reason):
    if not ok:
        raise ValueError(str(reason))


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def schedule(blocks, orders):
    check(blocks > 0 and blocks % 2 == 0, "Use a positive even number of blocks")
    check(orders and all(len(order) == 2 for order in orders), "Expected paired case names")
    for block in range(blocks):
        # Rotate the controls and reverse order. Every block has A/B and B/A.
        entries = orders
        offset = (block * 2) % len(entries)
        entries = entries[offset:] + entries[:offset]
        for index, pair in enumerate(entries):
            if block % 2:
                pair = pair[::-1]
            yield f"{block:03d}-{index}-{pair}", pair


def paired(records, measures, names):
    check(records and len(records) % 2 == 0, "Missing paired observation")
    groups = {}
    offsets = {}
    seen = set()
    for left, right in zip(records[::2], records[1::2]):
        order = left["order"]
        check(left["pair"] == right["pair"] and left["pair"] not in seen and
              order == right["order"] == left["case"] + right["case"] and
              left["case"] in names and right["case"] in names, "Mismatched or repeated pair")
        seen.add(left["pair"])
        check(all(math.isfinite(side[k]) for side in (left, right) for k in measures), "Non-finite measure")
        sign = 1 if order[0] <= order[1] else -1
        row = {k: sign * (right[k] - left[k]) for k in measures}
        key = "".join(sorted(order))
        groups.setdefault(key, []).append(row)
        offsets.setdefault(order, []).append(row)

    def distribution(values):
        values = sorted(values)
        median = statistics.median(values)
        return {"n": len(values), "median": median, "min": values[0], "max": values[-1],
                "negative": sum(y < 0 for y in values),
                "mad": statistics.median(abs(v - median) for v in values)}

    def collate(data):
        return {k: {m: distribution(r[m] for r in runs) for m in measures} for k, runs in data.items()}

    cases = {k: [r for r in records if r["case"] == k] for k in names}
    return cases, collate(cases), collate(groups), collate(offsets)


def measure(output, manifest, entries, fingerprints, *, key="fingerprints", timeout=90):
    entries = list(entries)
    output.mkdir(exist_ok=False, parents=True)
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf8")
    env = {k: v for k, v in os.environ.items()
           if k not in ("STUDIO_GPU_TRACE", "VK_LAYER_VALIDATE_SYNC", "VK_INSTANCE_LAYERS")}
    for _, _, _, argv, folder in entries:
        folder.mkdir()
        with (folder / "stdout.log").open("wb") as log:
            start = time.perf_counter()
            subprocess.run(argv, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=timeout, env=env)
            elapsed = (time.perf_counter() - start) * 1000
        (folder / "run.json").write_text(json.dumps({"argv": argv, "elapsed_ms": elapsed}), encoding="utf8")
        print(folder.name, round(elapsed), "ms", flush=True)
    check(manifest[key] == fingerprints(), "Runtime assets changed during measurement")
    (output / "verified.json").write_text(json.dumps(manifest[key], indent=2), encoding="utf8")
