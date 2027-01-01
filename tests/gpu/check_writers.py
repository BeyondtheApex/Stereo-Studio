"""Exercise the production host with independent file clocks and shared producers."""
import argparse
from bisect import bisect_left
from fractions import Fraction as F
import hashlib
import json
import math
import os
from pathlib import Path
import subprocess
import tempfile

from check_deferred import require, run
from check_scheduled import emitted, fields, read_metrics

ROOT = Path(__file__).resolve().parents[2]
SCENES = Path(os.environ.get("STUDIO_TEST_SCENES", ROOT / "tests/gpu"))
WALL_CLOCK = SCENES == ROOT / "tests/runtime/visual"
PIXELS = 320 * 180
STEP = F(1, 90)
# The display clock, both camera clocks and the three shutter taps share
# this rational oracle. The renderer uses double-precision absolute times.
SHUTTER = ((-F(1, 540), .2), (F(0), .6), (F(1, 540), .2))


def file_hash(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def bake(node, directory):
    for case in ("timed", "integrate", "reference", "freeze"):
        key = directory / (case + ".txt")
        key.write_text(case, encoding="utf8")
        cmd = [node, "authoring/build.mjs", SCENES / "Writers.ts", "--asset", "case=" + str(key)]
        subprocess.run([*cmd, "--out", directory / (case + ".ir.json")], cwd=ROOT, check=True, timeout=90)
        if case == "timed":
            subprocess.run([*cmd, "--types-only"], cwd=ROOT, check=True, timeout=90)
            if WALL_CLOCK:
                live = directory / "realtime.ir.json"
                subprocess.run([node, "authoring/build.mjs", SCENES / "RealtimeWriters.ts",
                                "--asset", "case=" + str(key), "--out", live], cwd=ROOT, check=True, timeout=90)
                runtime = json.loads(live.read_bytes())
                indexed = json.loads((directory / "timed.ir.json").read_bytes())
                require(runtime.pop("runtime") == {"base": {"simulation": "realtime"}}, "Missing wall clock")
                require(runtime["contract"].pop("startup") == 1, "Missing startup contract")
                require(runtime == indexed, "Clock selection changed the camera workload")


def samples(times, integrate):
    result = []
    for at in times:
        taps = {}
        for offset, weight in (SHUTTER if integrate else [(F(0), 1.)]):
            time = max(F(0), at + offset)
            taps[time] = taps.get(time, 0.) + weight
        result.append((at, taps))
    return result


def plan(mode, n, frames=None):
    if mode == "realtime":
        # The wall clock starts at the first displayed frame. Derive deadlines
        # from independent CPU timestamps, without rounding through time_s.
        stamps = [int(row["frame_start_ns"]) for row in frames]
        require(len(stamps) == n and all(a < b for a, b in zip(stamps, stamps[1:])), stamps)
        display = [F(t - stamps[0], 1_000_000_000) for t in stamps]
        require(display[-1] >= F(1, 3), "Wall playback did not cover the last indexed exposure")
    else:
        display = [i * STEP for i in range(n)]
    if mode in {"freeze", "reference"}:
        deadlines = [display[::12]] * 4
    else:
        def due(hz):
            if mode == "realtime":
                return [display[bisect_left(display, F(i, hz))] for i in range(1 + int(display[-1] * hz))]
            return [(math.ceil(i * 90 / hz) * STEP if mode == "live" else F(i, hz))
                    for i in range(1 + int(display[-1] * hz))]
        deadlines = [due(15), due(24), due(15), due(24), [display[-1]]]
    tracks = [samples(values, mode == "integrate") for values in deadlines]
    requests = {t: set() for t in display}
    for i, track in enumerate(tracks):
        for _, taps in track:
            for t in taps:
                requests.setdefault(t, set()).add(i)
    return set(display), tracks, {t: requests[t] for t in sorted(requests)}


def validate(directory, mode, n, log):
    csv = read_metrics(directory / "frames.csv")
    display, tracks, demands = plan(mode, n, csv)
    graph = emitted(log, "gpu_outputs")
    ordinal = {t: i for i, t in enumerate(demands)}
    require(len(csv) == len(graph) == len(demands), (mode, len(csv), len(graph), len(demands)))
    read_bytes = 0
    shown = 0
    for i, (time, consumers) in enumerate(demands.items()):
        r, g = csv[i], graph[i]
        present = time in display
        require(int(r["frame"]) == g["frame"] == i and g["submissions"] == 1, (i, g))
        require(int(r["presentation"]) == shown and int(r["presented"]) == present and
                int(r["tick"]) == int(time * 120) and abs(float(r["time_s"]) - time) < 1.e-7,
                (mode, i, time, r["tick"], r["time_s"]))
        shown += present
        if mode in {"reference", "freeze"}:
            lenses = len(consumers - {3}) if mode == "reference" else int(2 in consumers)
            head = True
        else:
            lenses = int(0 in consumers) + int(1 in consumers)
            head = present or 4 in consumers
            if g["blits"] != int(3 in consumers):
                totals = [line for line in log.splitlines() if line.startswith("encoder_submitted=")]
                raise AssertionError((mode, i, g, totals))
        require(g["views"] == 2 * head + lenses and g["batches"] == head + lenses, (mode, i, g))
        require(g["read_bytes"] == int(r["render_readback_bytes"]), (mode, i, g))
        read_bytes += g["read_bytes"]
    require(shown == n, (mode, shown))
    frozen = emitted(log, "frozen_camera")
    if mode == "freeze":
        q, = frozen
        require(q["captured"] == q["drawn"] == 6 and q["stages"] == 21 and
                q["joined"] == 3 and q["deliveries"] == 9 and
                not any(q[k] for k in ("rejected", "pending", "cancelled", "held_bytes", "undelivered")), q)
        require([r["capture"] for r in emitted(log, "gpu_frozen") if r["capture"]] == [2, 2, 2],
                "Both immutable views must share one shutter admission")
        read_bytes += q["tail_read_bytes"]
    else:
        require(not frozen, "Unexpected delayed work")
    expected = PIXELS * 8  # one final stereo PNG pair
    receipts = []
    bounded = mode in {"live", "realtime"}
    if bounded:
        encoders = [fields(line) for line in log.splitlines() if line.startswith("encoder_submitted=")]
        writers = emitted(log, "photos")
        require(len(encoders) == len(writers) == len(tracks), (mode, encoders, writers))
    for i, track in enumerate(tracks):
        manifest, = (directory / "shots" / f"output-{i}").rglob("manifest.jsonl")
        records = [json.loads(line) for line in manifest.read_text(encoding="utf8").splitlines()]
        require(len(records) == len(track), (mode, i, len(records), len(track)))
        proof = []
        width, height, layers = (160, 90, 1) if i == 3 and len(tracks) == 5 else (320, 180, 2 if i == 4 else 1)
        payload = width * height * layers * 8
        expected += payload * len(track)
        if bounded:
            queue, sink = encoders[i], writers[i]
            # The default three slots include both reserved readbacks and
            # frames being written. All requests, including the final pair,
            # must have left both queues before shutdown.
            require(queue["encoder_submitted"] == queue["accepted"] == len(track) and
                    0 < queue["peak_pending"] <= 3 and 0 < queue["peak_held_bytes"] <= 3 * payload and
                    not any(queue[k] for k in ("pending", "held_bytes", "cancelled", "rejected")), queue)
            require(sink["submitted"] == sink["written"] == len(track) and
                    0 < sink["peak_bytes"] <= 3 * payload and
                    not any(sink[k] for k in ("dropped", "failed", "invalid", "skipped", "skipped_readbacks")), sink)
        for j, (entry, (when, taps)) in enumerate(zip(records, track)):
            frame = ordinal[when]
            require(entry["status"] == "written" and entry["frame"] == frame and
                    entry["version"] == int(csv[frame]["version"]) and
                    (entry["width"], entry["height"], entry["layers"]) == (width, height, layers), entry)
            timing = entry["timing"]
            require(abs(timing["sampleSeconds"] - when) < 1.e-8 and
                    timing["physicsTick"] == int(when * 120) and
                    ("displaySeconds" in timing) == (when in display), (mode, frame, timing))
            if mode == "integrate":
                s = entry["shutter"]
                require(s["exposureIndex"] == j and len(s["taps"]) == len(taps), s)
                for actual, (at, weight) in zip(s["taps"], taps.items()):
                    require(actual["frame"] == ordinal[at] and actual["tick"] == int(at * 120) and
                            actual["version"] == int(csv[ordinal[at]]["version"]) and
                            abs(actual["seconds"] - at) < 1.e-8 and abs(actual["weight"] - weight) < 1.e-7, actual)
            else:
                require("shutter" not in entry, "Unexpected exposure integration")
            files = {name: file_hash(manifest.parent / entry["path"] / name) for name in entry["files"]}
            require("linear.exr" in files and len(files) == 1 + 2 * layers, files)
            if layers == 2:
                require(files["left.png"] != files["right.png"], "Stereo was duplicated")
            proof.append((entry["frame"], entry["version"], timing, entry.get("shutter"), files))
        receipts.append(proof)
    require(read_bytes == expected, (mode, read_bytes, expected))
    require(receipts[0] == receipts[2], "Shared camera did not deliver identical samples")
    if mode in {"reference", "freeze"}:
        require(receipts[0] == receipts[3], "The duplicate frozen target changed the source")
    require(receipts[0][0][-1] != receipts[1][0][-1], "Separate cameras used the same image")
    shots = sum(map(len, tracks))
    if mode == "integrate":
        require(sum(int(row["exposure_writes"]) for row in csv) == shots, "Duplicate shutter completion")
    clock, = emitted(log, "camera_clock")
    require(clock["requests"] == shots and not clock["skipped"], clock)
    summary = dict(display=n, samples=len(csv), delivered=list(map(len, tracks)), read_bytes=read_bytes,
                   ticks=int(csv[-1]["tick"]), frozen=frozen)
    if mode in {"live", "realtime"}:
        elapsed = int(csv[-1]["frame_start_ns"]) - int(csv[0]["frame_start_ns"])
        require(elapsed > 0, "Non-increasing clock")
        summary["host_hz"] = (n - 1) * 1.e9 / elapsed
    if mode == "realtime":
        require("simulation_clock=realtime display_clock=wall" in log and "physics=inactive" in log and
                "physics steps=0 " in log and shots >= 31, (clock, summary))
    return summary, (receipts, [file_hash(directory / name) for name in ("view.png", "view-right.png")])


def exercise(args, out):
    cases = args.cases or out
    if not args.cases:
        bake(args.node, cases)
    summary = {}
    modes = ["timed", "live", "integrate", "reference", "freeze"]
    if WALL_CLOCK:
        modes.append("realtime")
    for mode in modes:
        scene = "timed" if mode == "live" else mode
        # One additional wall-clock display covers the last 1/3 s deadline
        # when the first sample was slightly later than the pacer's origin.
        n = 25 if mode in {"reference", "freeze"} else {"live": 31, "realtime": 32}.get(mode, 16)
        pipeline = [] if mode == "realtime" else ["--pipeline-simulation"]
        flags = ["--photo-every", 12] if n == 25 else ["--exact"] if n == 16 else []
        root = out / mode
        root.mkdir()
        log = run([args.player, "--headless", "--validate", "--profile", "--size", "320x180", "--shadow", 256,
                   "--fps", 90, "--rate", 120, *pipeline, "--workers", 4,
                   "--program", cases / f"{scene}.ir.json", "--frames", n, "--capture", root / "shots",
                   "--metrics", root / "frames.csv", "--shot", root / "view.png", *flags], root / "player.log")
        require("Vulkan errors=0 warnings=0" in log, log[-1200:])
        data, proof = validate(root, mode, n, log)
        if mode == "reference":
            reference = proof
        if mode == "freeze":
            require(reference == proof, "Freezing changed a version, timestamp, file or displayed eye")
        summary[mode] = data
        print(mode, data, flush=True)
    (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--node", default="node")
    parser.add_argument("--player", type=Path, required=True)
    parser.add_argument("--cases", type=Path)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    if args.out:
        args.out.mkdir(parents=True, exist_ok=False)
        exercise(args, args.out)
    else:
        with tempfile.TemporaryDirectory(dir=os.environ.get("FRAME_WORK")) as tmp:
            exercise(args, Path(tmp))
