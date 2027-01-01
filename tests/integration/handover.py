"""Exercise independent animation clocks, tracking handovers and capture in one application."""
import argparse
import hashlib
import json
import math
from pathlib import Path
import subprocess
import tempfile

from body_targets import ROOT, rows, v
from frame_compare import compare_frames


def require(value, message):
    if not value:
        raise ValueError(message)


def digest(file):
    return hashlib.sha256(file.read_bytes()).hexdigest()


def lines(file):
    return [json.loads(line) for line in file.read_text(encoding="utf8").splitlines()]


def near(a, b, label, tolerance=1e-6):
    require(abs(a-b) <= tolerance, f"{label}: expected {b}, got {a}")


def interpolate(t, points):
    for (a, x), (b, y) in zip(points, points[1:]):
        if t <= b:
            return x + (y-x)*(t-a)/(b-a)
    raise ValueError(f"Outside the authored interval: {t}")


def owners(tick):
    right = "timeline"
    if 30 <= tick < 90 or 150 <= tick < 210:
        right = "replay"
    elif 90 <= tick < 120:
        right = "unavailable"
    return right, "replay" if 60 <= tick < 150 else "timeline"


def hand(value, tick, side):
    right, left = owners(tick)
    expected = left if side == "left" else right
    require(value["owner"] == expected and not value["grip"] and not value["cancelled"],
            f"Wrong hand owner or button state at {tick}: {value}")
    if expected == "unavailable":
        require(not value["targeted"], f"Unavailable controller acquired a target at {tick}")
    if expected != "replay":
        return
    if side == "left":
        stamp, target = .5, [.21, 1.19, .26]
    elif tick < 90:
        stamp = .32 if tick < 60 else .22
        phase = min(1., (tick-30)/30)
        target = [-.26+.02*phase, 1.18+.03*phase, .269+.01*phase]
    else:
        stamp = 1.25 if tick < 180 else 1.5
        phase = min(1., (tick-150)/30)
        target = [-.27+.02*phase, 1.19+.02*phase, .284-.014*phase]
    near(value["timestamp"], stamp, f"Recording stamp at {tick}")
    near(math.dist(value["position"], target), 0., f"Replayed {side} hand at {tick}")


def controls(events):
    cues = ["first", "both", "lost", "resume", "swap", "reverse", "release"]
    markers = [e for e in events if e["type"] == "marker"]
    require([e["name"] for e in markers] == cues, "Missing, duplicated or reversed marker")
    expected = [(0, "right", "timeline"), (30, "right", "replay"),
                (60, "left", "replay"), (90, "right", "unavailable"),
                (120, "right", "timeline"), (150, "right", "replay"), (150, "left", "timeline"),
                (210, "right", "timeline")]
    observed = [(e["tick"], e["hand"], e["owner"]) for e in events
                if e["type"] == "ownership"]
    require(len(events) == len(expected)+len(cues) and observed == expected, f"Wrong ownership transitions: {observed}")
    require([e["serial"] for e in events] == list(range(1, len(events)+1)), "Missing event receipts")
    for i, marker in enumerate(markers, 1):
        tick = 30*i
        command = marker["name"] in {"both", "resume", "swap", "release"}
        require(marker["tick"] == tick and marker["owner"] == owners(tick)[0] and
                marker["commands"] == int(command), f"Wrong marker receipt: {marker}")
        if command:
            require(marker.get("firstInputTick") == marker.get("sampleTick") == tick,
                    f"Action did not take effect on the declared step: {marker}")
        require(all(e["serial"] < marker["serial"] for e in events
                    if e["type"] == "ownership" and e["tick"] == tick),
                f"Ownership changed too late for {marker}")


def render(player, program, folder, start, count, parallel=False):
    folder.mkdir()
    command = [player, "--program", program, "--headless", "--validate", "--profile",
               "--size", "320x180", "--shadow", 256, "--time", start/60, "--frames", count,
               "--fps", 60, "--rate", 120, "--workers", 4 if parallel else 0,
               "--sequence", folder/"frames", "--events", folder/"events.jsonl",
               "--input-log", folder/"input.jsonl", "--actors", folder/"actors.csv",
               "--bodies", folder/"bodies.csv", "--metrics", folder/"metrics.csv",
               "--capture", folder/"take"]
    if parallel:
        command += ["--parallel-frame", "--pipeline-simulation"]
    run = subprocess.run(list(map(str, command)), cwd=ROOT, text=True, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, encoding="utf8", errors="replace", timeout=90)
    (folder/"run.log").write_text(run.stdout, encoding="utf8")
    require(not run.returncode and "Vulkan errors=0 warnings=0" in run.stdout and "dropped_events=0" in run.stdout,
            run.stdout[-1600:])
    actors = rows(folder/"actors.csv")
    frames = rows(folder/"metrics.csv")
    events = lines(folder/"events.jsonl")
    inputs = lines(folder/"input.jsonl")
    data = [r for r in inputs if r["kind"] == "input"]
    fixed = [r for r in inputs if r["kind"] == "fixed_input"]
    require(len(actors) == 2*count and len(frames) == len(data) == count, "Missing samples")
    for i, (frame, selected) in enumerate(zip(frames, data, strict=True)):
        left_eye = folder/"frames"/f"f{i:06d}.png"
        right_eye = folder/"frames"/f"f{i:06d}-right.png"
        require(left_eye.read_bytes() != right_eye.read_bytes(), f"Repeated the same eye at frame {i}")
        tick = 2*(i+start)
        global_time = interpolate(tick/120, [(0,0), (.5,1), (.75,1), (1,1.5), (1.5,.5), (2,2)])
        local_time = interpolate(global_time, [(0,0), (.5,1), (1,1), (1.5,.5), (2,2)])
        lead, other = actors[i*2:i*2+2]
        require(lead["name"] == "$lead" and other["name"] == "other", "Actor identity changed")
        require(selected["tick"] == int(frame["tick"]) == tick, f"Clock mismatch at {tick}")
        near(float(other["yaw"]), .06 if 60 <= tick < 120 else 0., f"Yaw override at {tick}")
        near(float(lead["local_s"]), global_time, f"Lead clock at {tick}")
        near(float(other["local_s"]), local_time, f"Secondary clock at {tick}")
        for side in ("right", "left"):
            hand(selected[side], tick, side)
            shift = math.hypot(*v(lead, side+"_surface_"))
            if selected[side]["owner"] == "timeline":
                require(float(lead[side+"_reach"]) > 0 and .001 < shift < .0361,
                        f"Missing surface constraint at {tick} on the {side} hand")
            else:
                require(float(lead[side+"_reach"]) < 0 and shift == 0.,
                        f"Contact overrode the controller at {tick} on the {side} hand")
                near(math.dist(v(lead, side+"_palm_"), selected[side]["position"]), 0.,
                     f"Controller wrist drift at {tick} on the {side} hand", .0001)
    if start == 0:
        require([r["tick"] for r in fixed] == list(range(1, 241)), "Incomplete fixed input trace")
        controls(events)
    for record in fixed:
        hand(record["right"], record["tick"], "right")
    captures = {}
    for path in (folder/"take").glob("*/f*/frame.json"):
        photo = json.loads(path.read_bytes())
        index = photo["frame"]
        require(0 <= index < count and index not in captures and
                photo["layers"] == 2 and photo["status"] == "written" and
                not photo["invalidDepth"] and not photo["nonFiniteSamples"] and
                photo["version"] == int(frames[index]["version"]) and
                photo["timing"]["physicsTick"] == (index+start)*2,
                f"Stale or duplicate capture in {path}")
        near(photo["timeSeconds"], (index+start)/60, f"Capture clock at frame {index}")
        require((path.parent/"left.png").read_bytes() != (path.parent/"right.png").read_bytes(),
                f"Identical eyes in {path}")
        captures[index] = path.parent
    expected = {count-1, *(i-start for i in (30, 75) if start <= i < start+count)}
    require(captures.keys() == expected, f"Missing or replayed shutter at start {start}: {captures.keys()}")
    return actors, captures


def compare_reference(reference, program, serial, outputs, shots):
    old = json.loads((reference/"report.json").read_bytes())
    require(old["inputs"][program.name] == digest(reference/program.name) == digest(program),
            "The archived and current input programs differ")
    for name, current in outputs.items():
        require(old["outputs"][name] == digest(reference/"serial"/name) == current,
                f"Archived execution differs in {name}")
    require(sorted(shots) == old["captures"], "Capture schedule changed")
    captures = {json.loads(p.read_bytes())["frame"]: p.parent
                for p in (reference/"serial/take").glob("*/f*/frame.json")}
    require(captures.keys() == shots.keys(), "Incomplete archived captures")
    for frame, folder in shots.items():
        require(compare_frames(captures[frame], folder)["images"] == 2,
                f"Capture changed at frame {frame}")
    result = compare_frames(reference/"serial/frames", serial/"frames")
    require(result["images"] == 242, "Incomplete archived display frames")
    return dict(report=digest(reference/"report.json"), stereo=result)


def check_mixed(actors):
    # Independent scalar oracle, including the discontinuity at animation .75.
    keys = [(0, 0), (.25, .02), (.5, -.01), (.75, .03), (1, .01), (1.5, -.015), (2, 0)]
    ease = (lambda u: u*u, lambda u: u, lambda u: 0, lambda u: u*u*(3-2*u),
            lambda u: u*(2-u), lambda u: 4*u**3 if u < .5 else 1-4*(1-u)**3)
    peak_yaw = peak_root = 0.
    for row in actors[::2]:
        t = float(row["local_s"])
        expected = 0.
        for (a, x), (b, y), curve in zip(keys[:-1], keys[1:], ease, strict=True):
            if a <= t < b:
                expected = x+(y-x)*curve((t-a)/(b-a))
                break
        yaw = float(row["yaw"])
        peak_yaw = max(peak_yaw, abs(yaw-expected))
        # The imported source advances one metre per loop. Scale cancels
        # the target height, and the projected root rotates with actor yaw.
        travel = -1.5*.003*t
        root = [math.sin(expected)*travel, 0., math.cos(expected)*travel]
        peak_root = max(peak_root, math.dist(root, v(row, "root_")))
    require(peak_yaw < 1e-6 and peak_root < 2e-6, f"Curve/root drift {peak_yaw} {peak_root}")
    return dict(samples=len(actors)//2, peakYawRadians=peak_yaw, peakRootMeters=peak_root)


def check(player, node, out, reference, mixed=False):
    program = out/"handover.ir.json"
    source = "handover-mix" if mixed else "handover"
    subprocess.run([node, "authoring/build.mjs", f"tests/authoring/{source}.ts", "--out", program],
                   cwd=ROOT, check=True, timeout=90)
    def fingerprint():
        package = [player, *player.parent.glob("*.dll"),
                   *(p for p in (player.parent/"spv").rglob("*") if p.is_file())]
        return {program.name: digest(program),
                **{p.relative_to(player.parent).as_posix(): digest(p) for p in sorted(package)}}

    pinned = fingerprint()
    serial, parallel = out/"serial", out/"parallel"
    baseline, shots = render(player, program, serial, 0, 121)
    _, repeated = render(player, program, parallel, 0, 121, True)
    outputs = {}
    for name in ("actors.csv", "bodies.csv", "input.jsonl", "events.jsonl"):
        outputs[name] = digest(serial/name)
        require(outputs[name] == digest(parallel/name), f"Parallel drift in {name}")
    pictures = compare_frames(serial/"frames", parallel/"frames")
    require(pictures["images"] == 242, "Incomplete stereo output")
    for index, folder in shots.items():
        require(compare_frames(folder, repeated[index])["images"] == 2, "Incomplete capture")
    worst = 0.
    seeks = ((14, 4), (29, 4), (36, 10), (59, 4), (72, 20), (104, 5)) if mixed else ((36, 10), (72, 20))
    checked = [check_mixed(baseline)] if mixed else []
    for start, count in seeks:
        result, _ = render(player, program, out/f"seek-{start}", start, count)
        if mixed:
            checked.append(check_mixed(result))
        for actor, ref in zip(result, baseline[2*start:2*(start+count)], strict=True):
            for side in ("left", "right"):
                for joint in ("palm", "wrist", "elbow", "surface"):
                    field = f"{side}_{joint}_"
                    distance = math.dist(v(actor, field), v(ref, field))
                    require(distance <= .0001, f"Seek drift on {field}, tick {actor['tick']}: {distance}")
                    worst = max(worst, distance)
    require(pinned == fingerprint(), "Workload changed during verification")
    result = dict(inputs=pinned, outputs=outputs, stereo=pictures, captures=sorted(shots),
                  fixedSteps=240, seekPeakMeters=worst)
    if mixed:
        result["curves"] = checked
    if reference:
        result["reference"] = compare_reference(reference, program, serial, outputs, shots)
    print(json.dumps(result, indent=2))
    (out/"report.json").write_text(json.dumps(result, indent=2)+"\n", encoding="utf8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--studio", type=Path, required=True)
    parser.add_argument("--node", default="node")
    parser.add_argument("--out", type=Path)
    parser.add_argument("--mixed", action="store_true", help="Also exercise all six curves, masked gestures and root extraction")
    parser.add_argument("--reference", type=Path, help="Compare a previous complete run with the same IR")
    args = parser.parse_args()
    if args.out:
        args.out.mkdir(parents=True, exist_ok=False)
        check(args.studio.resolve(), args.node, args.out.resolve(), args.reference, args.mixed)
    else:
        with tempfile.TemporaryDirectory(prefix="studio-handover-") as tmp:
            check(args.studio.resolve(), args.node, Path(tmp), args.reference, args.mixed)
