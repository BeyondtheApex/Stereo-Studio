"""Verify the delayed GPU consumer and the player using the existing studio."""
import argparse
import csv
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def run(cmd, log):
    child = subprocess.run(list(map(str, cmd)), stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           encoding="utf8", errors="replace", timeout=120,
                           env={**os.environ, "STUDIO_GPU_TRACE": "1"})
    log.write_text(child.stdout, encoding="utf8")
    require(child.returncode == 0, child.stdout[-2400:])
    return child.stdout


def images(folder):
    manifest, = folder.rglob("manifest.jsonl")
    frames = [json.loads(line) for line in manifest.read_text(encoding="utf8").splitlines()]
    result = {}
    for shot in frames:
        if shot["status"] == "gaps":
            require(shot["dropped"] == shot["count"] > 1 and not shot["invalid"], shot)
            continue
        if shot["status"] == "dropped":
            continue
        require(shot["status"] == "written" and shot["layers"] == 1 and
                shot["width"] == 320 and shot["height"] == 180, shot)
        frame = shot["frame"]
        require(frame not in result, "Duplicate delivery")
        files = {name: hashlib.sha256((manifest.parent / shot["path"] / name).read_bytes()).hexdigest()
                 for name in shot["files"]}
        require(set(files) == {"linear.exr", "mono.dng", "mono.png"}, files)
        result[frame] = (shot["version"], shot["timing"], files)
    return result


def check_withdrawal(native, player, cases, out):
    out.mkdir()
    text = run([native, player.parent, cases, out, "--withdraw"], out / "native.log")
    match = re.search(r"withdraw batches=(\d+) central=(\d+) color=(\d+) cancelled=4 deliveries=4", text)
    require(match, text[-1200:])
    both, central, color = map(int, match.groups())
    require(both > central > color >= 320 * 180 * 8, match.groups())
    ready, paused = (images(out / label) for label in ("ready", "paused"))
    require(list(ready) == [28, 31] and ready == paused, "Spurious cancellation or changed surviving color")
    print(match.group())


def exercise(native, player, cases, out):
    log = run([native, player.parent, cases, out], out / "native.log")
    oracle, delayed = images(out / "oracle"), images(out / "delayed")
    require(list(delayed) == [0, 3, 4] and oracle == delayed, "Delayed pixels or metadata changed")
    require("deferred accepted=3 cancelled=2 rejected=1" in log, "Missed rejection or cancellation")
    gap_manifest, = (out / "tight").rglob("manifest.jsonl")
    gap = json.loads(gap_manifest.read_text(encoding="utf8"))
    require(gap["frame"] == 14 and gap["lastFrame"] == 16 and gap["status"] == "gaps"
            and gap["dropped"] == 3 and gap["count"] == 3, gap)
    switched = images(out / "switched")
    require(list(switched) == [20, 22] and switched == images(out / "matching"), "Camera policy changed the image")
    rotated, = (out / "switched").rglob("manifest.jsonl")
    entries = [json.loads(line) for line in rotated.read_text(encoding="utf8").splitlines()]
    require([(row["status"], row["frame"], row.get("count", 1)) for row in entries] ==
            [("gaps", 18, 2), ("written", 20, 1), ("dropped", 21, 1), ("written", 22, 1)], entries)
    require("coalesced writers=3 snapshots=1 deliveries=2 cancelled=1 rejected=3 stages=4" in log,
            "Missing shared producer proof")
    ready, paused = (images(out / label) for label in ("ready", "paused"))
    require(list(ready) == [23] and ready == paused, "The later reader lost the original image")
    for label in ("withdrawn", "ready", "paused"):
        manifest, = (out / label).rglob("manifest.jsonl")
        rows = list(map(json.loads, manifest.read_text(encoding="utf8").splitlines()))
        accepted = [] if label == "withdrawn" else [("written", 23)]
        require([(s["status"], s["frame"]) for s in rows] == accepted + [("dropped", 24)], rows)
    print("Held and retired", list(delayed), "across policies", list(switched))
    check_withdrawal(native, player, cases, out / "withdraw")
    base = [player, "--headless", "--validate", "--size", "320x180", "--shadow", 256,
            "--program", cases / "encoder.ir.json", "--fps", 90, "--rate", 120,
            "--workers", 4, "--frames", 36]
    for label, flags in (("live", ["--photo-hz", 15]), ("exact", ["--exact", "--photo-every", 6])):
        metrics = out / (label + ".csv")
        text = run([*base, "--metrics", metrics, "--capture", out / label, *flags], out / (label + ".log"))
        require("Vulkan errors=0 warnings=0" in text, "Vulkan diagnostics")
        require("encoder_submitted=6 accepted=6 rejected=0 cancelled=0 pending=0" in text, text[-1200:])
        with metrics.open(newline="", encoding="utf-8-sig") as stream:
            rows = list(csv.DictReader(stream))
        frames = images(out / label)
        require(len(rows) == 36 and list(frames) == list(range(0, 36, 6)), "Incorrect camera clock")
        for i, (version, timing, _) in frames.items():
            require(int(rows[i]["version"]) == version and int(rows[i]["tick"]) == timing["physicsTick"] and
                    abs(timing["sampleSeconds"] - i / 90) < 1e-7, (i, timing))
        routes = re.findall(r"gpu_outputs frame=(\d+) pipelines=2 views=3 batches=2 submissions=1 .*?read_bytes=(\d+)", text)
        require(len(routes) == 36 and all(int(n) == (320*180*8 if int(i) in frames else 0) for i, n in routes),
                "Unrequested readback, wrong size or second consumer submission")
        print(label, "single-layer camera", list(frames))

    require(images(out / "live") == images(out / "exact"), "Clock changed captured image or camera metadata")
    # Throttle the actual EXR, DNG and PNG writer. Every missed sample must be
    # rejected upstream, before any transfer, preserving shutter order.
    metrics = out / "slow.csv"
    text = run([*base, "--metrics", metrics, "--capture", out / "slow", "--photo-every", 1,
                "--disk-mib-s", 1], out / "slow.log")
    require("Vulkan errors=0 warnings=0" in text, "Vulkan diagnostics during saturation")
    manifest, = (out / "slow").rglob("manifest.jsonl")
    with metrics.open(newline="", encoding="utf-8-sig") as stream:
        rows = list(csv.DictReader(stream))
    require(len(rows) == 36, "Simulation stopped under writer pressure")
    actual = []
    cursor = 0
    for line in manifest.read_text(encoding="utf8").splitlines():
        entry = json.loads(line)
        count = entry.get("count", 1)
        require(count >= 1 and cursor == entry["index"] == entry["frame"] and
                entry["version"] == int(rows[cursor]["version"]), entry)
        if entry["status"] == "written":
            actual.append(cursor)
        elif entry["status"] == "gaps":
            require(count == entry["dropped"] and cursor + count - 1 == entry["lastFrame"], entry)
        else:
            require(entry["status"] == "dropped", entry)
        cursor += count
    reads = [i for i, row in enumerate(rows) if int(row["render_readback_bytes"])]
    require(cursor == 36 and 0 < len(actual) < 36 and reads == actual, (cursor, reads, actual))
    require(f"encoder_submitted={len(actual)} accepted={len(actual)} rejected={36-len(actual)} "
            "cancelled=0 pending=0" in text, "Late rejection wasted GPU bandwidth")
    print("Throttled writer accepted", actual, "of", cursor)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("native", "player", "cases"):
        parser.add_argument("--" + key, type=Path, required=True)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    inputs = (args.native.resolve(), args.player.resolve(), args.cases.resolve())
    if args.output:
        args.output.mkdir(exist_ok=False, parents=True)
        exercise(*inputs, args.output.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="studio-deferred-") as directory:
            exercise(*inputs, Path(directory))
