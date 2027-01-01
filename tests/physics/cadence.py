"""Controlled comparison of direct lease retention and immutable device copies.
Clock ratios are simulated. This native compute workload has no image or display.
Validation reads only finished float4 output, never a count or a dispatch decision.
"""
from __future__ import annotations

import argparse
import csv
import hashlib
import json
import math
from pathlib import Path
import statistics
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from bench import distribution, require

WARMUP, END, PERIOD, DELAY = 60, 300, 6, 15
CPU = ("physics", "plan", "compile", "record", "submit", "wait", "retire")
TIMES = ("wall", *CPU, "gpu", "simulate", "fetch", "sdk_gpu", "sdk_wait")


def audit(path: Path, count: int, frozen: bool, profile: bool, *, reuse: bool = False):
    require(not reuse or frozen, "Reuse needs device copies")
    with path.open(newline="", encoding="utf-8") as f:
        data = [{k: float(v) if k.endswith("_us") else int(v) for k, v in row.items()}
                for row in csv.DictReader(f)]
    require(data, f"No recorded frames {path}")
    raw = path.with_suffix(".csv.bin").read_bytes()
    stride = count * 16
    size = data[0]["source_bytes"]
    require(size > 0 and len(data) == END + DELAY and len(raw) == stride * END // PERIOD,
            f"Wrong recording extent {path}")
    storage = ("sdk_device_bytes", "sdk_mapped_bytes", "publish_device_bytes", "publish_mapped_bytes")
    tracks_storage = any(k in data[0] for k in storage)
    require(not tracks_storage or all(k in data[0] for k in storage), "Incomplete storage counters")
    pending = issued = 0
    tracks_memory = "allocations" in data[0] and "idle_bytes" in data[0]
    require(("allocations" in data[0]) == ("idle_bytes" in data[0]), "Incomplete memory counters")
    require(tracks_memory or not reuse, "Missing reuse counters")
    for i, r in enumerate(data):
        tag = f"{path.name} frame {i}"
        begin = int(i < END and i % PERIOD == 0)
        due = int(i >= DELAY and (i - DELAY) % PERIOD == 0)
        issued += begin
        pending += begin - due
        reserved = min(issued, math.ceil(DELAY / PERIOD)) if reuse else pending
        if tracks_storage:
            require(all(r[k] >= 0 for k in storage) and
                    ((r["sdk_device_bytes"] > 0 and r["publish_device_bytes"] > 0)
                     if profile else not any(r[k] for k in storage)), f"Invalid storage {tag}")
        if tracks_memory:
            allocated = int(frozen and begin and (not reuse or issued <= math.ceil(DELAY / PERIOD)))
            require(r["allocations"] == allocated and r["idle_bytes"] == (reserved - pending) * size,
                    f"Wrong allocation lifetime {tag}")
        expected = (i + 1) * 120 // 90
        require(r["frame"] == i and r["tick"] == expected and r["elements"] == count and
                r["source_bytes"] == size, f"Changed producer {tag}")
        require(r["requested"] == begin and r["delivered"] == due and
                r["delivered_tick"] == (expected - 20 if due else 0) and
                r["pending"] == pending and 0 <= pending <= 3, f"Lost or late request {tag}")
        require(r["slots"] == 5 and r["pinned"] == (0 if frozen else pending) and
                r["retained_bytes"] == r["pinned"] * size and
                r["resident_bytes"] == (reserved * size if frozen else 0) and
                r["copy_bytes"] == (begin * size if frozen else 0), f"Wrong ownership {tag}")
        require(r["submits"] == 1 and r["tasks"] == 6 + begin * (2 + int(frozen)) + due * 6 and
                r["validation_bytes"] == (begin + due) * stride and not r["upload_bytes"],
                f"Unexpected commands or transfers {tag}")
        sample = i if begin else i - DELAY
        bits = struct.unpack_from("<I", raw, sample // PERIOD * stride + 4)[0] if begin or due else 0
        require(r["current_y_bits"] == bits * begin and r["delivered_y_bits"] == bits * due,
                f"Incorrect output {tag}")
        require(all(math.isfinite(r[k + "_us"]) and r[k + "_us"] >= 0 for k in TIMES) and
                abs(sum(r[k + "_us"] for k in CPU) - r["wall_us"]) < .001, f"Bad clocks {tag}")
        require(0 <= r["sdk_timed"] <= r["sdk_submits"] and
                (r["px_submits"] > 0) == profile and (r["simulate_us"] > 0) == profile,
                f"Unexpected diagnostic mode {tag}")
    require(not pending, "Unretired slow work")
    active = data[WARMUP:END]
    def timing(field, condition=None):
        return distribution([r[field + "_us"] for r in active if not condition or r[condition]])

    memory = {}
    if tracks_memory:
        memory = dict(allocationsTotal=sum(r["allocations"] for r in data),
                      allocationsTimed=sum(r["allocations"] for r in active),
                      idleBytesPeak=max(r["idle_bytes"] for r in data))
    if tracks_storage:
        memory["storagePeaks"] = {k: max(r[k] for r in active) for k in storage}
    return dict(digest=hashlib.sha256(raw).hexdigest(), sourceBytes=size, frames=len(active), **memory,
                missed=sum(r["wall_us"] > 1e6 / 90 for r in active),
                peaks={k: max(r[k] for r in active) for k in ("retained_bytes", "resident_bytes", "pending")},
                totals={k: sum(r[k] for r in active) for k in
                        ("requested", "delivered", "validation_bytes", "copy_bytes", "submits",
                         "px_submits", "sdk_submits", "sdk_timed", "barriers", "cache_hits")},
                us={name: timing(name) for name in TIMES},
                requestUs={name: timing(name, "requested") for name in ("wall", "plan", "gpu")},
                deliverUs={name: timing(name, "delivered") for name in ("wall", "retire", "gpu")})


def identity(exe):
    return {p.name: hashlib.sha256(p.read_bytes()).hexdigest()
            for p in [exe, *sorted(exe.parent.glob("*.dll"))]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--counts", nargs="+", type=int, default=[129, 1025])
    parser.add_argument("--pairs", type=int, default=6)
    parser.add_argument("--controls", type=int, default=3)
    parser.add_argument("--diagnostic", type=int, default=2)
    modes = ("direct", "frozen", "reuse")
    parser.add_argument("--reference", choices=modes, default="direct")
    parser.add_argument("--candidate", choices=modes, default="frozen")
    args = parser.parse_args()
    require(args.reference != args.candidate, "Choose different comparison policies")
    require(1 <= args.pairs <= 100 and 1 <= args.controls <= 100 and 0 <= args.diagnostic <= 100,
            "Invalid comparison count")
    require(len(set(args.counts)) == len(args.counts) and all(1 <= v <= 4096 for v in args.counts),
            "Invalid workload")
    exe, out = args.exe.resolve(), args.out.resolve()
    artifacts = identity(exe)
    out.mkdir(parents=True, exist_ok=False)
    policies = (args.reference, args.candidate)
    groups = {"paired": args.pairs, args.reference: args.controls, args.candidate: args.controls,
              "diagnostic": args.diagnostic}
    runs, signatures, device = [], {}, None
    for repeat in range(max(groups.values())):
        for count in (args.counts[::-1] if repeat % 2 else args.counts):
            for case, limit in groups.items():
                if repeat >= limit:
                    continue
                profile = case == "diagnostic"
                pair_modes = (case, case) if case in policies else policies
                order = [1, 0] if repeat % 2 else [0, 1]
                pair = {}
                for slot in order:
                    mode = pair_modes[slot]
                    tag = f"{count}-{case}-{repeat:02}-{slot}-{mode}"
                    path = out / (tag + ".csv")
                    cmd = [str(exe), "--cadence-" + mode, str(count), str(path)]
                    if profile:
                        cmd.append("--profile")
                    child = subprocess.run(cmd, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                           timeout=90, text=True, errors="replace")
                    (out / (tag + ".log")).write_text(child.stdout, encoding="utf-8")
                    require(child.returncode == 0, f"{tag} failed {child.stdout[-1024:]}")
                    graphics = next((s for s in child.stdout.splitlines() if s.startswith("device=")), "")
                    device = device or graphics
                    require(graphics == device and "validation=0" in device, f"Device changed {tag}")
                    result = audit(path, count, mode != "direct", profile, reuse=mode == "reuse")
                    signature = result["digest"], result["sourceBytes"]
                    require(signatures.setdefault(count, signature) == signature,
                            f"Different sphere data {tag}")
                    pair[slot] = result["us"]["wall"]["p95"]
                    runs.append(dict(case=case, count=count, mode=mode, slot=slot, run=repeat, command=cmd,
                                     **result))
                print(count, case, repeat, "P95 us", pair[0], pair[1], flush=True)
    require(identity(exe) == artifacts, "Binary changed")
    summary = {}
    for count in args.counts:
        for case, limit in groups.items():
            if not limit:
                continue
            both = [[r["us"]["wall"]["p95"] for r in sorted(runs, key=lambda x:x["run"])
                     if r["count"] == count and r["case"] == case and r["slot"] == slot] for slot in (0, 1)]
            delta = [b-a for a, b in zip(*both, strict=True)]
            summary[f"{count}-{case}"] = dict(deltaUs=delta, medianUs=statistics.median(delta),
                                               absMedianUs=statistics.median(map(abs, delta)))
    payload = dict(device=device, artifacts=artifacts, policies=policies, warmup=WARMUP, end=END, delay=DELAY,
                   runs=runs, comparison=summary)
    (out / "results.json").write_text(json.dumps(payload, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
