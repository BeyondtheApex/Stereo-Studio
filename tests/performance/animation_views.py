"""Replay the palette counter trace against protocol-3 fixed workload timings.

The detailed trace and the timing captures are separate processes. Match
each frame, including warmup, to catch shifted sleeve controls and repeated
uploads which totals or P95 would hide. No renderer or driver needed here.
"""
from __future__ import annotations
import argparse
from collections import Counter
import csv
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/performance"))
import trends
from workloads import read, require, sha


def records(text, tag):
    for line in text.splitlines():
        if line.startswith(tag + " "):
            words = line.split()[1:]
            fields = dict(word.split("=", 1) for word in words)
            require(len(fields) == len(words), f"Duplicate field in {tag}")
            yield {k: int(v) for k, v in fields.items() if not k.endswith("_us")}


def traffic(base, probe, expected):
    """The frozen cast has one installation and two non-empty segments per actor."""
    for log in (base, probe):
        require("Vulkan errors=0 warnings=0" in log, "Missing clean shutdown")
    schedule = list(records(probe, "gpu_schedule"))
    require(list(records(base, "gpu_schedule")) == schedule, "Changed graph")
    slots = sum(item["prime"] for item in schedule)
    frames, actors = expected["frames"], expected["actors"]
    require(slots > 0 and len(schedule) == slots + frames, "Unexpected slot or frame count")
    allocations = []
    lengths = []
    delivered = list(records(probe, "gpu_outputs"))
    require(delivered == list(records(base, "gpu_outputs")), "Changed graph output or transfer")
    outputs = iter(delivered)
    for i, (graph, pose, kernel) in enumerate(zip(
            schedule, records(probe, "skin_publication"), records(probe, "skin_dispatch"), strict=True)):
        frame = i - slots
        version = 0 if frame < 0 else (1 << 40) | frame
        require(graph["prime"] == int(frame < 0) and graph["frame"] == max(frame, 0) and
                pose["display"] == kernel["display"] == version and pose["sequence"] == i + 1,
                f"Missing or stale publication at {frame}")
        require(pose["generation"] == pose["world"] == 1 and pose["actors"] == actors and
                kernel["groups"] == expected["groups"], f"Unexpected publication or skin count at {frame}")
        pair = pose["jointSlot"], pose["shapeSlot"]
        if frame < 0:
            allocations.append(pair)
        else:
            require(pair == allocations[frame % slots], f"Unexpected allocation at {frame}")
        require(pose["copies"] == 2 * actors and pose["flushes"] == 2, f"Extra copy or flush at {frame}")
        require(pose["joints"] == expected["joints"] and pose["morphs"] == expected["morphs"] and
                pose["payload"] == pose["joints"] + pose["morphs"] and
                pose["totalWeight"] - pose["morphs"] in (0, 8 * actors), f"Bad payload at {frame}")
        if frame >= 0:
            out = next(outputs, None)
            size = pose["joints"] + pose["totalWeight"] + expected["other"]
            require(out and out["frame"] == frame and out["submissions"] == 1 and
                    out["upload_bytes"] == size and out["read_bytes"] == 0, f"Extra transfer at {frame}")
            lengths.append(size)
    ids = {n for pair in allocations for n in pair}
    require(len(ids) == 2 * slots and 0 not in ids, "Aliased or missing allocations")
    require(next(outputs, None) is None, "Unexpected output")
    return lengths


def match(rows, lengths):
    for frame, (row, size) in enumerate(zip(rows, lengths, strict=True)):
        require(int(row["frame"]) == frame and int(row["render_upload_bytes"]) == size and
                int(row["render_readback_bytes"]) == 0, f"Traffic changed at {frame}")


def audit(counts, results, frozen, cpu):
    counters = read(counts / "raw.json")
    data = read(results)
    require(data["protocol"] == 3 and data.get("stereo") and counters["exclude_from_trends"] and
            counters["workload"] == data["workload"], "Unmatched trace, load or stereo proof")
    batch = trends.read_batch(results, frozen, cpu)
    require(batch.keys() == counters["cases"].keys(), "Incomplete scaling series")
    for name, (group, a, c) in batch.items():
        spec = counters["cases"][name]
        require(group["hostScopeVersion"] == 2 and spec["actors"] == group["roles"] and
                spec["frames"] == group["frames"], "Expected same actors, frames and host scope")
        paths = [counts / f"{name}-{i:02d}.log" for i in (0, 1)]
        require(sha(paths[1]) == spec["checksum"], "Changed counter log")
        logs = []
        for path in paths:
            log = path.read_text()
            hw = [line for line in log.splitlines() if line.startswith(
                ("device=", "raster_samples=", "avatar_vertices="))]
            _, state = trends.summarize(path.with_suffix(".csv"), data["settings"], group["frames"])
            require(hw == group["hardware"] and state == group["state"], "Different hardware, quality or state")
            logs.append(log)
        lengths = traffic(*logs, spec)
        for run in data["runs"]:
            if run["case"] == name:
                file = results.parent / run["log"] / "frame.csv"
                with file.open(encoding="utf-8-sig", newline="") as stream:
                    try:
                        match(csv.DictReader(stream), lengths)
                    except (ValueError, KeyError) as error:
                        raise ValueError(f"{file}: {error}") from error
        signals = {key: trends.changes([a, c], key)["flag"] for key in c["values"]}
        yield dict(case=name, frames=len(lengths), rounds=c["rounds"], uploadBytes=Counter(lengths),
                   signals={key: v for key, v in signals.items() if v != "stable"})


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("counts", "results", "frozen"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--cpu", required=True)
    args = parser.parse_args()
    report = list(audit(args.counts.resolve(), args.results.resolve(), args.frozen.resolve(), args.cpu))
    print(json.dumps(report, ensure_ascii=False, indent=2))
