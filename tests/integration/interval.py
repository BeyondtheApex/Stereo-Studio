"""Exercise the same fixed input, world and scene under display gaps and exact cameras."""
import argparse
import csv
import hashlib
import json
import math
from pathlib import Path
import re
import sys
import tempfile
from fractions import Fraction

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/entities"))
from behavior_playback import call, require, write

RATES = (30, 60, 90, 144)
CASES = {"off": (0, 0), "instant": (24, 1), "eight": (24, 8),
         "fractional": (Fraction(24000, 1001), 8)}


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def lines(path):
    with path.open(encoding="utf8") as stream:
        return [json.loads(line) for line in stream]


def collect(player, node, path, stalled):
    program = path / "range.ir.json"
    call(node, ROOT / "authoring/build.mjs", ROOT / "tests/runtime/range.ts", "--out", program)
    source = json.loads(program.read_text(encoding="utf8"))
    require(source["runtime"]["base"]["clock"]["endSeconds"] == 10, "Lost typed range")
    del source["sequence"]["shutter"]
    single = write(path / "instant.ir.json", source)
    args = [player, "--headless", "--size", "128x80", "--shadow", 256, "--workers", 4,
            "--exact", "--parallel-frame", "--pipeline-simulation", "--validate"]
    for flags, reason in [(["--until", "0.1", "--time", "0.1"], "half-open"),
                          (["--time", "11"], "half-open"),
                          (["--frames", "901"], "Frame count conflicts"),
                          (["--paused"], "uninterrupted"), (["--loop"], "uninterrupted")]:
        call(*args, "--program", program, *flags, error=reason)
    for name, (hz, taps) in CASES.items():
        case = path / name
        case.mkdir()
        command = [*args, "--program", single if taps == 1 else program,
                   "--metrics", case / "frames.csv", "--events", case / "events.jsonl",
                   "--input-log", case / "input.jsonl"]
        if hz:
            command.extend(["--capture", case / "photos"])
            if hz != 24:
                command.extend(["--photo-hz", float(hz)])
        else:
            command.append("--no-capture")
        log = call(*command)
        (case / "log.txt").write_text(log, encoding="utf8")
        print("collected", name, flush=True)
    log = call(stalled, player.parent, program, path)
    (path / "gap.log").write_text(log, encoding="utf8")


def fixed(rows, events):
    steps = [r for r in rows if r["kind"] == "fixed_input"]
    require(len(steps) == 1200, "Missing or replayed fixed input")
    for tick, r in enumerate(steps, 1):
        hand = r["right"]
        require(r["epoch"] == 1 and r["tick"] == tick and abs(r["transport"] - tick / 120) < 1e-10,
                f"Unexpected fixed tick {tick}")
        stamp = 0 if tick < 11 else .091 if tick == 11 else .098 if tick < 1200 else 10
        require(hand["timestamp"] == stamp and hand["grip"] == (tick == 11) and not hand["cancelled"],
                f"Wrong edge, source time or cancellation at {tick}")
    # A marker records the crossed transport boundary. A button is sampled
    # at the first eligible step end. They need not use the same tick number.
    signals = [{k: v for k, v in r.items() if k not in ("frame", "presented")} for r in events]
    require([(r["name"], r["transport"]) for r in signals if r["type"] == "marker"] ==
            [("press", .091), ("release", .098), ("trailing", 9.998), ("end", 10)],
            "Repeated or omitted interval event")
    require([r["owner"] for r in signals if r["type"] == "ownership"] == ["replay", "timeline"],
            "Wrong input ownership")
    return steps, signals


def photos(d, hz, taps, frames, samples):
    manifests = list(d.glob("photos/*/manifest.jsonl"))
    require(len(manifests) == int(bool(hz)), "Missing or unrequested capture")
    records = lines(manifests[0]) if hz else []
    require(len(records) == (240 if hz else 0), "Incorrect output count")
    skew = 0.
    hasher = hashlib.sha256()
    for i, record in enumerate(records):
        when = float(Fraction(i, 1) / hz)
        frame = record["frame"]
        timing = record["timing"]
        require(record["status"] == "written" and record["index"] == i and
                record["version"] == int(frames[frame]["version"]) and frames[frame]["photo"] == "1" and
                record["layers"] == 2 and record["eyes"] == ["left", "right"] and
                timing["physicsTick"] == samples[frame]["tick"] and not record["nonFiniteSamples"],
                f"Invalid camera source or incomplete pair at {i}")
        skew = max(skew, *(abs(x-when) for x in
                            [record["timeSeconds"], timing["sampleSeconds"], samples[frame]["transport"]]))
        shutter = record.get("shutter")
        require(bool(shutter) == (taps > 1), "Unexpected integration mode")
        if shutter:
            require(shutter["exposureIndex"] == i and len(shutter["taps"]) == taps,
                    "Lost tap or exposure ordinal")
            for j, tap in enumerate(shutter["taps"]):
                index = tap["frame"]
                at = when + (j+.5)*.016/taps
                require(0 <= tap["seconds"] < 10 and tap["weight"] == 1/taps and
                        tap["version"] == int(frames[index]["version"]) and tap["tick"] == samples[index]["tick"]
                        and tap["tick"] == math.floor((at+1e-9)*120), f"Inconsistent exposure {i} sample {j}")
                skew = max(skew, abs(tap["seconds"]-at), abs(samples[index]["transport"]-at))
        root = manifests[0].parent
        directory = (root / record["path"]).resolve()
        require(directory.parent == root.resolve() and json.loads(
                (directory / "frame.json").read_text(encoding="utf8")) == record, "Different written metadata")
        require(len(record["files"]) == 5 and
                set(record["files"]) == {"linear.exr", "left.png", "right.png", "left.dng", "right.dng"},
                "Missing stereo artifact")
        for name in sorted(record["files"]):
            file = directory/name
            require(file.stat().st_size > 0, "Empty output")
            hasher.update(bytes.fromhex(digest(file)))
    require(skew < 1e-10, "Accumulated fractional or tap timing drift")
    return dict(count=len(records), worstSeconds=skew, files=hasher.hexdigest())


def check_all(path, player, stalled):
    reference = None
    summary = {}
    for name, (hz, taps) in CASES.items():
        d = path/name
        rows = lines(d/"input.jsonl")
        result = fixed(rows, lines(d/"events.jsonl"))
        if reference is None:
            reference = result
        require(result == reference, f"{name} changed authoritative steps or events")
        samples = [r for r in rows if r["kind"] in ("input", "sample_input")]
        with (d/"frames.csv").open(encoding="utf-8-sig", newline="") as stream:
            frames = list(csv.DictReader(stream))
        log = (d/"log.txt").read_text(encoding="utf8")
        tail = re.search(r"^interval_end tick=1200 completed=1200 tail_steps=(\d+) elapsed_ms=([.\d]+)", log, re.M)
        require(tail and "Vulkan errors=0 warnings=0" in log and "physics steps=1200 " in log and
                "endSeconds_source=program" in log and
                f"rendered={len(frames)} presented=900 " in log and "dropped_events=0" in log, log[-1200:])
        require(sum(int(r["sim_steps"]) for r in frames)+int(tail[1]) == 1200 and
                sum(int(r["photo"]) for r in frames) == (240 if hz else 0) and
                sum(int(r["exposure_taps"]) for r in frames) == (1920 if taps == 8 else 0) and
                sum(int(r["exposure_writes"]) for r in frames) == (240 if taps == 8 else 0),
                f"Unexplained work in {name}")
        shown, prior = 0, -1.
        for index, (r, s) in enumerate(zip(frames, samples, strict=True)):
            t = s["transport"]
            require(prior < t < 10 and s["frame"] == int(r["frame"]) == index and
                    s["tick"] == int(r["tick"]) == math.floor((t+1e-9)*120) and
                    int(r["version"]) == (1 << 40) + index and
                    s["presentation"] == int(r["presentation"]) == shown,
                    f"Wrong time or version at {name}/{index}")
            if int(r["presented"]):
                require(s["kind"] == "input" and abs(t-shown/90) < 1e-10, "Display drift")
                shown += 1
            else:
                require(s["kind"] == "sample_input", "An exposure claimed a display")
            prior = t
        require(shown == 900, "Missing stereo display")
        def p95(field):
            return sorted(float(r[field]) for r in frames)[math.ceil(len(frames)*.95)-1]
        summary[name] = dict(frames=len(frames), displays=shown, steps=len(result[0]),
                             events=len(result[1]), remaining=int(tail[1]), tailMs=float(tail[2]),
                             cpu95=p95("frame_ms"), gpu95=p95("gpu_ms"),
                             readBytes=sum(int(r["render_readback_bytes"]) for r in frames),
                             output=photos(d,hz,taps,frames,samples))
    log = (path / "gap.log").read_text(encoding="utf8")
    for hz in RATES:
        pattern = (fr"^gap display_hz={hz} frames=(\d+) skipped=(\d+) start_tick=6 end_tick=12 "
                   r"steps=1200 stall_ms=([.\d]+)")
        hit = re.search(pattern, log, re.M)
        skipped = sum(.05 < i/hz < .1 for i in range(hz*10))
        require(hit and int(hit[1]) == 10*hz-skipped and int(hit[2]) == skipped and float(hit[3]) >= 49.,
                f"Incomplete {hz} Hz gap exercise")
        result = fixed(lines(path/f"{hz}-input.jsonl"), lines(path/f"{hz}-events.jsonl"))
        require(result == reference, f"Display gap changed fixed inputs or events at {hz} Hz")
        summary[str(hz)] = dict(frames=int(hit[1]), stallMs=float(hit[3]), skipped=skipped, steps=len(result[0]))
    files = {f.relative_to(path).as_posix(): digest(f) for f in sorted(path.rglob("*"))
             if f.is_file() and "photos" not in f.parts and f.name != "results.json"}
    return dict(player=digest(player), gap=digest(stalled), files=files, cases=summary)


def exercise(p, folder):
    if not p.replay:
        folder.mkdir(parents=True)
        collect(p.player,p.node,folder,p.gap)
    result = check_all(folder,p.player,p.gap)
    file = folder / "results.json"
    if p.replay:
        require(json.loads(file.read_text(encoding="utf8")) == result, "Different interval evidence")
    else:
        write(file,result)
    print(json.dumps(result["cases"], indent=2))


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--player", type=Path, required=True)
    cli.add_argument("--gap", type=Path, required=True)
    cli.add_argument("--node", default="node")
    cli.add_argument("--out", type=Path)
    cli.add_argument("--replay", action="store_true")
    options = cli.parse_args()
    options.player = options.player.resolve(strict=True)
    options.gap = options.gap.resolve(strict=True)
    if options.out:
        exercise(options,options.out.resolve())
    elif options.replay:
        cli.error("Supply the retained --out folder")
    else:
        with tempfile.TemporaryDirectory() as temp:
            exercise(options,Path(temp)/"take")
