"""Matched, reproducible TS camera comparisons on the regular player.

All lanes use the same stereo view, simulation, output format, image size
and 15 Hz shutter. A missing exposure makes the comparison invalid. The
25 microsecond stress case remains in check_scheduled.py.
"""
import argparse
import csv
import hashlib
import json
import math
from pathlib import Path
import re
import statistics

from check_deferred import images
from check_scheduled import check_gpu, emitted, read_metrics
from compare_deferred import FIXED, LIMIT, SAMPLE_BYTES, STRIDE, TOTAL, WARMUP
from compare_deferred import check, digest, paired, schedule, snapshot
from compare_frozen import measure


CASES = {"a": "only", "b": "event", "c": "sustained"}
CLOCKS = {"a": None, "b": dict(clock="event", event="capture", snapshot="frozen"),
          "c": dict(clock="progressive", event="capture", snapshot="frozen", budgetUs=400)}
SHOTS = list(range(0, TOTAL, STRIDE))
TOTALS = ("draws", "over", "interval_over", "tail_submissions", "tail_gpu_us", "copy_bytes",
          "read_bytes", "upload_bytes", "photos", "paused", "measured", "over_budget")


def programs(player, cases):
    first = None
    fingerprints = snapshot(player, cases / "camera-only.ir.json")
    for key, mode in CASES.items():
        path = cases / f"camera-{mode}.ir.json"
        data = json.loads(path.read_text(encoding="utf8"))
        policy = data["outputs"]["pipelines"][1].pop("schedule", None)
        check(policy == CLOCKS[key], f"Wrong schedule in {path.name}")
        if first is None:
            first = data
        check(data == first, "Only the camera clock or budget may change")
        fingerprints[mode] = digest(path)
    return fingerprints


def runs(index, output):
    for group, order in schedule(index["blocks"], orders=["aa", "ab", "cc", "ba", "cb", "ac", "bb", "bc", "ca"]):
        for i, case in enumerate(order):
            name = f"{group}-{i}{case}"
            root = Path(index["output"]) / name
            program = Path(index["cases"]) / f"camera-{CASES[case]}.ir.json"
            argv = [index["player"], "--program", str(program), *FIXED, "--interpolate-physics",
                    "--capture", str(root / "shots"), "--photo-hz", "15",
                    "--metrics", str(root / "frames.csv"), "--shot", str(root / "display.png")]
            yield group, order, case, argv, output / name


def summarize(folder, case, argv):
    saved = json.loads((folder / "run.json").read_text(encoding="utf8"))
    check(saved["argv"] == argv, "Changed arguments")
    rows = read_metrics(folder / "frames.csv")
    log = (folder / "stdout.log").read_text(encoding="utf8", errors="replace")
    check(len(rows) == TOTAL and "Vulkan errors=0 warnings=0" in log and
          f"physics=direct frames={TOTAL}" in log and " errors=0 warnings=0 sdk_" in log and
          "gpu_outputs " not in log, f"Platform or validation mismatch in {folder.name}")
    check_gpu(rows)
    photos = images(folder / "shots")
    check(list(photos) == SHOTS and f"photos submitted={len(SHOTS)} written={len(SHOTS)} dropped=0 failed=0" in log,
          f"Missing, late or reordered exposures in {folder.name}")
    left, right = [digest(folder / f) for f in ("display.png", "display-right.png")]
    check(left != right, "Stereo display collapsed")
    for i, row in enumerate(rows):
        check(int(row["frame"]) == i and int(row["tick"]) == i * 4 // 3 and int(row["presented"]) == 1 and
              int(row["version"]) == (1 << 40) + i and int(row["valid"]) == 1 and
              int(row["photo"]) == (i in SHOTS), f"World or shutter mismatch at {i}")
        if i in photos:
            version, timing, _ = photos[i]
            check(version == int(row["version"]) and timing["physicsTick"] == int(row["tick"]) and
                  abs(timing["sampleSeconds"] - i / 90) < 1e-7, f"Exposure metadata mismatch at {i}")
        check((int(row["frozen_copy_bytes"]) > 0) == (i in SHOTS and case != "a"),
              f"Unexpected frozen copy at {i}")
    check(sum(int(r["sim_steps"]) for r in rows) == 142, "Unexpected simulation cadence")
    skip = {"frame_start_ns", "render_readback_bytes", "draws", "frozen_copy_bytes"}
    columns = [k for k in rows[0] if k not in skip and not k.endswith("_ms")]
    state = hashlib.sha256(json.dumps([columns, [[r[k] for k in columns] for r in rows]]).encode()).hexdigest()
    key = {"device": next(l for l in log.splitlines() if l.startswith("device=")), "state": state,
           "left": left, "right": right, "shots": photos}
    frozen = emitted(log, "frozen_camera")
    check(len(frozen) == int(case != "a"), "Unexpected camera dispatch")
    if frozen:
        result, = frozen
        check(result["drawn"] == result["captured"] == len(SHOTS) and result["stages"] == len(SHOTS) * 3 and
              all(result[k] == 0 for k in ("pending", "held_bytes", "rejected", "undelivered", "cancelled")),
              f"Camera leak or loss in {folder.name}")
        check((result["measured"] > 0) == (case == "c"), "Unexpected timing controller")
    else:
        result = {}
    stats = {k: result.get(k, 0) for k in ("max_lag_frames", "peak_bytes", "paused", "measured",
                                          "over_budget", "tail_submissions", "tail_gpu_us")}
    stats["max_sample_lag_frames"] = int(re.search(r"max_sample_lag_frames=(\d+)", log)[1])
    check(stats["max_sample_lag_frames"] >= stats["max_lag_frames"], "Writer preceded the completed camera")
    stats.update({"draws": sum(int(r["draws"]) for r in rows) + result.get("tail_draws", 0),
                  "read_bytes": sum(int(r["render_readback_bytes"]) for r in rows) + result.get("tail_read_bytes", 0),
                  "upload_bytes": sum(int(r["render_upload_bytes"]) for r in rows),
                  "copy_bytes": sum(int(r["frozen_copy_bytes"]) for r in rows), "photos": len(photos),
                  "wall_ms": float(re.search(r"rendered=\d+ presented=\d+ wall_ms=([\d.]+)", log)[1]),
                  "process_ms": saved["elapsed_ms"]})
    check(stats["draws"] == 5 * TOTAL + (2 if case == "a" else 4) * len(SHOTS) and
          stats["read_bytes"] == SAMPLE_BYTES * (1 + len(SHOTS)), "Unaccounted work")
    timed = rows[WARMUP:]
    values = {k: [float(r[k]) for r in timed] for k in
              ("frame_ms", "wait_ms", "submit_ms", "gpu_ms", "physics_ms", "prepare_ms",
               "animation_ms", "frozen_copy_ms", "frozen_replay_ms")}
    values["interval_ms"] = [(int(a["frame_start_ns"]) - int(b["frame_start_ns"])) / 1e6
                             for a, b in zip(timed, rows[WARMUP-1:])]
    stats["over"] = sum(t > LIMIT for t in values["frame_ms"])
    stats["interval_over"] = sum(t > LIMIT for t in values["interval_ms"])
    for k in ("gpu_ms", "submit_ms", "frame_ms", "frozen_copy_ms"):
        values["sample_" + k] = [v for r, v in zip(timed, values[k]) if int(r["photo"])]
    for k, sequence in values.items():
        check(all(math.isfinite(v) and v >= 0 for v in sequence), k)
        stats[k + "_p50"] = statistics.median(sequence)
        for pct in (95, 99):
            stats[f"{k}_p{pct}"] = sorted(sequence)[math.ceil(pct * len(sequence) / 100) - 1]
        stats[k + "_max"] = max(sequence)
    return key, stats


def report(output):
    index = json.loads((output / "manifest.json").read_text(encoding="utf8"))
    check(index["fingerprints"] == json.loads((output / "verified.json").read_text(encoding="utf8")),
          "Missing fixed-input verification")
    reference = None
    records = []
    for group, order, case, argv, folder in runs(index, output):
        key, stats = summarize(folder, case, argv)
        if reference is None:
            reference = key
        check(reference == key, f"Hardware, shutter, stereo display or state changed in {folder.name}")
        records.append({"pair": group, "order": order, "case": case, **stats})
    with (output / "runs.csv").open("w", encoding="utf8", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(records[0]))
        writer.writeheader()
        writer.writerows(records)
    modes, values, differences, orders = paired(records, list(stats), CASES)
    totals = {k: {field: sum(r[field] for r in batch) for field in TOTALS} for k, batch in modes.items()}
    summary = {**reference, "frames": len(records) * TOTAL, "timed": len(records) * (TOTAL - WARMUP),
               "cases": CASES, "totals": totals, "runs": values, "differences": differences, "orders": orders}
    (output / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf8")
    print(len(records), "processes", summary["timed"], "timed frames", "totals", totals)
    for pair, metrics in differences.items():
        print(pair, "median paired microseconds", {k: round(metrics[k]["median"] * 1e3, 2) for k in
              ("interval_ms_p95", "submit_ms_p95", "gpu_ms_p50", "gpu_ms_p95", "frame_ms_p95",
               "sample_submit_ms_p50", "sample_gpu_ms_p50")})


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--player", type=Path)
    parser.add_argument("--cases", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--blocks", type=int, default=6)
    parser.add_argument("--verify", action="store_true")
    args = parser.parse_args()
    output = args.output.resolve()
    if not args.verify:
        if not args.player or not args.cases:
            parser.error("Specify the studio player and case directory")
        player, cases = args.player.resolve(), args.cases.resolve()
        index = {"player": str(player), "cases": str(cases), "output": str(output), "blocks": args.blocks,
                 "fingerprints": programs(player, cases)}
        measure(output, index, runs(index, output), lambda: programs(player, cases))
    report(output)
