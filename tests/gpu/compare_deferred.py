"""Measure a local camera on the existing two-pipeline studio, with fixed A/A controls.

Requires the encoder case and the matching player from one build. Runs contain
the same end-of-run display grab, including the control that has no camera.
The slow writer exercises backpressure without changing image quality.

Pass --before with a frozen earlier player and --program camera-only.ir.json
for a two-build comparison. Both players then record every requested frame.
"""
import argparse
import csv
import hashlib
import json
import math
from pathlib import Path
import re
import statistics
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "performance"))
from paired import check, digest, measure, paired, schedule as ordered_pairs

TOTAL, WARMUP, STRIDE = 108, 18, 6
SAMPLE_BYTES = 320 * 180 * 8
FIXED = ["--headless", "--size", "320x180", "--shadow", "256",
         "--fps", "90", "--rate", "120", "--workers", "4",
         "--pipeline-simulation", "--frames", str(TOTAL)]
CASES = {"a": "display", "b": "display + 15 Hz", "c": "display + 15 Hz at 1 MiB/s"}
DEMAND = {"a": "eager camera", "b": "camera on request"}
COST = ("frame_ms", "interval_ms", "wait_ms", "submit_ms", "physics_ms", "animation_ms",
        "prepare_ms", "gpu_ms", "read_ms", "request_gpu_ms", "request_frame_ms")
LIMIT = 1000 / 90


def snapshot(exe, ir):
    base = exe.parent
    files = [exe, *base.glob("*.dll")]
    for folder in ("assets", "spv"):
        files.extend(f for f in (base / folder).rglob("*") if f.is_file())
    values = {str(f.relative_to(base)): digest(f) for f in files}
    check(len(values) > 4, "Expected deployed shaders and assets")
    return {"program": digest(ir), "runtime": values}


def schedule(blocks, comparing=False, orders=None):
    return ordered_pairs(blocks, orders or (["aa", "ab", "bb", "ba"] if comparing else
                                             ["aa", "ab", "bb", "ac", "ba"]))


def paths(output, manifest):
    for group, order in schedule(manifest["blocks"], "before" in manifest):
        for i, case in enumerate(order):
            yield group, order, case, output / f"{group}-{i}{case}"


def args_for(manifest, folder, case):
    exe, ir = manifest["player"], manifest["program"]
    if "before" in manifest:
        if case == "a":
            exe = manifest["before"]
        case = "b"  # Always record at the same rate in both builds.
    opts = ["--no-capture"] if case == "a" else ["--capture", str(folder / "shots"), "--photo-hz", "15"]
    if case == "c":
        opts += ["--disk-mib-s", "1"]
    return [str(exe), "--program", str(ir), *FIXED, "--metrics", str(folder / "frames.csv"),
            "--shot", str(folder / "display.png"), *opts]


def take(folder, case, rows, log):
    requests = list(range(0, TOTAL, STRIDE)) if case != "a" else []
    data = {}
    skipped = []
    if requests:
        manifest, = (folder / "shots").rglob("manifest.jsonl")
        cursor = 0
        for line in manifest.read_text(encoding="utf8").splitlines():
            entry = json.loads(line)
            i = entry["frame"]
            check(cursor == entry["index"] and requests[cursor] == i, entry)
            check(entry["version"] == int(rows[i]["version"]) and entry["layers"] == 1 and
                  entry["width"] == 320 and entry["height"] == 180, entry)
            check(entry["timing"]["physicsTick"] == int(rows[i]["tick"]) and
                  abs(entry["timing"]["sampleSeconds"] - i / 90) < 1e-7, entry)
            count = entry.get("count", 1)
            if entry["status"] == "written":
                check(count == 1 and set(entry["files"]) == {"linear.exr", "mono.dng", "mono.png"}, entry)
                data[i] = {n: digest(manifest.parent / entry["path"] / n) for n in entry["files"]}
            else:
                check(entry["status"] in ("dropped", "gaps") and
                      entry.get("lastFrame", i) == requests[cursor + count - 1] and
                      entry.get("dropped", 1) == count, entry)
                skipped.extend(requests[cursor:cursor + count])
            cursor += count
        check(cursor == len(requests), "Incomplete manifest")
        check(f"encoder_submitted={len(data)} accepted={len(data)} rejected={len(skipped)} "
              "cancelled=0 pending=0" in log, "Late rejection or leaked lease")
        check(f"photos submitted={len(requests)} written={len(data)} dropped={len(skipped)} "
              "failed=0 invalid=0 nonfinite=0" in log, "Unexpected camera result")
        check(f"skipped_readbacks={len(skipped)} " in log, "Missing early gate")
        check((not skipped if case == "b" else data and skipped), "Writer pressure did not match case")
    else:
        check("encoder_submitted=" not in log and "photos submitted=" not in log, "Unexpected capture")
    for i, r in enumerate(rows):
        check(int(r["photo"]) == int(i in requests), "Camera timing mismatch")
        check(int(r["render_readback_bytes"]) == SAMPLE_BYTES * ((i in data) + (i == TOTAL - 1)),
              f"Unexpected readback on frame {i}")
    return data, skipped


def inspect_run(folder, case, comparing=False):
    with (folder / "frames.csv").open(newline="", encoding="utf-8-sig") as stream:
        rows = list(csv.DictReader(stream))
    log = (folder / "stdout.log").read_text(encoding="utf8", errors="replace")
    check(len(rows) == TOTAL and "Vulkan errors=0 warnings=0" in log and
          f"physics=direct frames={TOTAL}" in log and " errors=0 warnings=0 sdk_" in log,
          f"Unexpected runtime diagnostics in {folder.name}")
    def draws(i):
        if not comparing:
            return 8
        return 7 if case == "a" or i % STRIDE == 0 else 5

    check(all((int(r["frame"]), int(r["tick"]), int(r["valid"]), int(r["presented"]), int(r["draws"])) ==
              (i, (4 * i) // 3, 1, 1, draws(i)) for i, r in enumerate(rows)), "World or draw mismatch")
    check(sum(int(r["sim_steps"]) for r in rows) == 142, "Unexpected simulation cadence")
    files, skipped = take(folder, "b" if comparing else case, rows, log)
    exclude = {"frame_start_ns", "photo", "sample_s", "render_readback_bytes"}
    if comparing:
        exclude.add("draws")  # Verified per frame above. All other state must be identical.
    columns = [k for k in rows[0] if k not in exclude and not k.endswith("_ms")]
    state = hashlib.sha256(json.dumps([[r[k] for k in columns] for r in rows]).encode()).hexdigest()
    window = rows[WARMUP:]
    costs = {k: [float(r[k]) for r in window] for k in COST if k in rows[0]}
    costs["interval_ms"] = [(int(a["frame_start_ns"]) - int(b["frame_start_ns"])) / 1e6
                            for a, b in zip(window, rows[WARMUP-1:])]
    # Counterfactual A uses the same request indices even when the camera is off.
    for k in ("gpu_ms", "frame_ms"):
        costs["request_" + k] = costs[k][::STRIDE]
        costs["idle_" + k] = [v for i, v in enumerate(costs[k]) if i % STRIDE]
    stats = {}
    for key, values in costs.items():
        check(all(math.isfinite(x) and x >= 0 for x in values), key)
        stats[key + "_p50"] = statistics.median(values)
        stats[key + "_p95"] = sorted(values)[math.ceil(.95 * len(values)) - 1]
        stats[key + "_p99"] = sorted(values)[math.ceil(.99 * len(values)) - 1]
    stats["draws"] = sum(int(r["draws"]) for r in window)
    stats["over"] = sum(v > LIMIT for v in costs["frame_ms"])
    stats["interval_over"] = sum(v > LIMIT for v in costs["interval_ms"])
    stats["camera_bytes"] = sum(int(r["render_readback_bytes"]) for r in window) - SAMPLE_BYTES
    stats["upload_bytes"] = sum(int(r["render_upload_bytes"]) for r in window)
    stats["wall_ms"] = float(re.search(r"rendered=108 presented=108 wall_ms=([\d.]+)", log).group(1))
    stats["process_ms"] = json.loads((folder / "run.json").read_text(encoding="utf8"))["elapsed_ms"]
    stats["written"] = len(files)
    stats["dropped"] = len(skipped)
    for key in ("peak_pending", "peak_held_bytes", "max_lag_frames", "handoffs"):
        value = re.search(r"\b" + key + r"=(\d+)", log)
        stats[key] = int(value.group(1)) if value else 0
    left, right = (digest(folder / f) for f in ("display.png", "display-right.png"))
    check(left != right, "Stereo images unexpectedly match")
    return {"state": state, "display": left, "right": right, "shots": files,
            "stats": stats, "device": next(l for l in log.splitlines() if l.startswith("device="))}


def report(out, manifest):
    records = []
    image_hashes = {}
    reference = None
    comparing = "before" in manifest
    names = DEMAND if comparing else CASES
    for group, order, case, folder in paths(out, manifest):
        saved = json.loads((folder / "run.json").read_text(encoding="utf8"))
        check(saved["argv"] == args_for(manifest, Path(manifest["path"]) / folder.name, case),
              "Changed arguments")
        result = inspect_run(folder, case, comparing)
        key = result["state"], result["display"], result["device"], result["right"]
        if not reference:
            reference = key
        check(reference == key, f"Different state, display image or hardware in {folder.name}")
        for frame, data in result["shots"].items():
            check(image_hashes.setdefault(frame, data) == data, f"Changed camera frame {frame}")
        records.append({"pair": group, "order": order, "case": case, **result["stats"]})
    check(len(image_hashes) == TOTAL // STRIDE, "Expected 18 unique shutter samples")
    with (out / "runs.csv").open("w", encoding="utf8", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=list(records[0]))
        writer.writeheader()
        writer.writerows(records)
    cases, runs, differences, orders = paired(records, list(result["stats"]), names)
    aggregate = {k: {m: sum(r[m] for r in group) for m in
                     ("written", "dropped", "over", "interval_over", "camera_bytes", "upload_bytes", "handoffs", "draws")}
                 for k, group in cases.items()}
    summary = {"frames": len(records) * TOTAL, "timed": len(records) * (TOTAL - WARMUP),
               "state": reference[0], "display": reference[1], "right": reference[3], "device": reference[2],
               "shots": image_hashes, "cases": names, "aggregate": aggregate, "runs": runs,
               "differences": differences, "orders": orders}
    (out / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf8")
    print(len(records), "processes,", summary["timed"], "timed frames")
    print("Aggregate", aggregate)
    for key, stats in summary["differences"].items():
        print(key, "median paired microseconds",
              {m: round(stats[m]["median"] * 1000, 2) for m in
               ("frame_ms_p50", "frame_ms_p95", "interval_ms_p95", "gpu_ms_p50",
                "request_gpu_ms_p50", "idle_gpu_ms_p50", "wait_ms_p95", "submit_ms_p95")})


def fingerprints(exe, ir, before):
    current = snapshot(exe, ir)
    if before is None:
        return current
    earlier = snapshot(before, ir)
    old = earlier["runtime"].pop(before.name)
    now = current["runtime"].pop(exe.name)
    check(old != now, "Expected distinct frozen executables")
    check(earlier == current, "Changed program, runtime libraries, assets or shaders")
    return {"common": current, "before": old, "after": now}


def execute(exe, ir, out, blocks, before=None):
    # Preserve emitted files verbatim. Rechecking is possible without a GPU.
    manifest = {"player": str(exe), "program": str(ir), "path": str(out),
                "blocks": blocks, "inputs": fingerprints(exe, ir, before)}
    if before:
        manifest["before"] = str(before)
    entries = ((group, order, case, args_for(manifest, folder, case), folder)
               for group, order, case, folder in paths(out, manifest))
    measure(out, manifest, entries, lambda: fingerprints(exe, ir, before), key="inputs", timeout=60)
    return manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--player", type=Path)
    parser.add_argument("--program", type=Path)
    parser.add_argument("--before", type=Path, help="Frozen player that still draws the independent camera every frame")
    parser.add_argument("--blocks", type=int, default=6)
    parser.add_argument("--verify", action="store_true", help="Recompute statistics from an existing output")
    opt = parser.parse_args()
    out = opt.output.resolve()
    if opt.verify:
        manifest = json.loads((out / "manifest.json").read_text(encoding="utf8"))
        check(json.loads((out / "verified.json").read_text(encoding="utf8")) == manifest["inputs"],
              "Missing or inconsistent input fingerprints")
    else:
        if not opt.player or not opt.program:
            parser.error("--player and --program are required for measurement")
        manifest = execute(opt.player.resolve(), opt.program.resolve(), out, opt.blocks,
                           opt.before.resolve() if opt.before else None)
    report(out, manifest)


if __name__ == "__main__":
    main()
