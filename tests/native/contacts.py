"""Follow one real controller lease through blocked motion, contact loss and replay."""
import argparse
import csv
import hashlib
import json
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "integration"))
from control_ipc import Client, ROOT, require, run
from process_inputs import replay as replay_previous, rows, take


def read(file):
    with file.open(encoding="utf8") as f:
        return list(csv.DictReader(f))


def save(file, data):
    file.write_text(json.dumps(data, indent=2, allow_nan=False) + "\n", encoding="utf8")


def environment(folder, loss):
    values = {k: v for k, v in os.environ.items() if not k.startswith("STUDIO_TEST_")}
    values["STUDIO_TEST_CONTACT_TRACE"] = str(folder / "solver.csv")
    if loss:
        values["STUDIO_TEST_PAIR_LIMIT"] = loss
    return values


def diagnostics(folder):
    return ["--input-log", folder / "input.jsonl", "--events", folder / "events.jsonl",
            "--actors", folder / "actors.csv", "--joints", folder / "joints.csv",
            "--sequence", folder / "eyes", "--no-capture"]


def live(player, node, root):
    blank = root / "empty.jsonl"
    blank.write_text("", encoding="utf8")
    scene = take(node, root, blank, "live")
    path = root / "record"
    replies, gestures = [], {}

    def request(client, op, expected, **params):
        result = client.request(op, **params)
        require(result["result"] == expected, (op, params, result))
        replies.append(result)
        return result

    def until(c, ready):
        for _ in range(100):
            status = request(c, "status", "snapshot")
            sample = status["status"].get("sample", {})
            if ready(sample):
                return status
        raise AssertionError(("No controller receipt", sample))

    def controls(channel, _proc):
        with Client(channel, timeout=12) as client:
            status = until(client, lambda row: row.get("tick", 0) >= 6)
            epoch = status["epoch"]
            source, = [s["source"] for s in client.sources()
                       if s["channel"] == "right" and s["writable"] and s["provider"] == "process"]
            request(client, "claim", "applied", source=source, epoch=epoch, ttlMs=8000)

            def send(label, position, grip, duration):
                stamp = request(client, "status", "snapshot")["clockUs"]
                pose = dict(position=position, pressed=grip, rotation=[0, 0, 0, 1])
                params = dict(source=source, epoch=epoch, ttlMs=8000, sampleUs=stamp, pose=pose)
                result = request(client, "pose", "applied", **params)
                identity = result["accepted"]
                gestures[label] = dict(input=identity, pose=pose)

                def received(sample):
                    answer = sample.get("solved", {})
                    return (answer.get("input") == identity and answer["pressed"] == grip
                            and not answer["cancelled"] and sample["tick"] >= answer["firstTick"] + duration)

                reply = until(client, received)
                if label == "held":
                    wrong = dict(params, pose=dict(position=[0, 0, 0], pressed=False),
                                 sampleUs=reply["clockUs"], epoch=epoch-1)
                    stale = request(client, "pose", "stale", **wrong)
                    require("accepted" not in stale, "Old generation advanced source")
                    until(client, received)
                return identity

            send("approach", [-.03, 1.26, .42], False, 36)
            send("blocked", [-.03, .93, .42], False, 45)
            send("clear", [-.03, 1.26, .42], False, 35)
            send("above", [-.27, 1.26, .32], False, 33)
            send("pick", [-.27, 1.163, .32], False, 25)
            send("held", [-.27, 1.160, .32], True, 22)
            send("lift", [-.19, 1.34, .32], True, 35)
            send("return", [-.27, 1.163, .32], True, 43)
            send("release", [-.27, 1.163, .32], False, 24)
            send("again", [-.27, 1.163, .32], True, 18)
            last = send("detach", [-.18, 1.37, .32], True, 32)
        with Client(channel, timeout=12) as client:
            status = until(client, lambda row: row.get("solved", {}).get("input") == last
                           and row["solved"]["cancelled"] and "right" not in row)
            request(client, "pose", "unowned", epoch=epoch, source=source, ttlMs=200,
                    sampleUs=status["clockUs"], pose=dict(position=[-.18, 1.37, .32], pressed=True))
            until(client, lambda row: row.get("tick", 0) > status["status"]["sample"]["tick"] + 8)
        save(path / "gestures.json", gestures)
        save(path / "replies.json", replies)

    run(player, scene, path, 450, controls, *diagnostics(path),
        environment=environment(path, "auto"), missing_contacts=2)
    return path


def replay(player, scene, folder, ticks, hz, loss, flags=(), workers=0, stereo=True):
    folder.mkdir()
    opts = diagnostics(folder)
    if not stereo:
        i = opts.index("--sequence")
        del opts[i:i+2]
    cmd = [player, "--headless", "--program", scene, "--preset", "fixed", "--time", 0,
           "--until", ticks/120, "--rate", 120, "--fps", hz, "--size", "320x180",
           "--shadow", 256, "--workers", workers, *flags, "--validate",
           "--profile", "--views", folder / "views.csv", "--metrics", folder / "frames.csv", *opts]
    process = subprocess.run(list(map(str, cmd)), cwd=ROOT, text=True, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, env=environment(folder, loss),
                             timeout=90, encoding="utf8", errors="replace")
    log = process.stdout
    (folder / "player.log").write_text(log, encoding="utf8")
    require(process.returncode == (2 if loss else 0) and "Vulkan errors=0 warnings=0" in log and
            "dropped_events=0" in log and f"interval_end tick={ticks} completed={ticks} " in log and
            f"presented={(ticks*hz+119)//120} " in log, log[-1500:])
    return folder


def solver_rows(folder):
    return [{k: (float(x) if k.startswith(("target_", "hand_", "prop_")) and k != "prop_table"
                 or k in ("vx", "vy", "vz") else int(x)) for k, x in row.items()}
            for row in read(folder / "solver.csv")]


def reduce_state(states, ignore_loss=False):
    skip = {"received_ns", "applied_ns", "feedback_ns"}
    if ignore_loss:
        skip.update(("capacity", "status", "decoded", "valid"))
    return [{k: v for k, v in row.items() if k not in skip} for row in states]


def timeline(events, ignore_loss=False):
    skip = {"frame", "sampleTick"}
    if ignore_loss:
        skip.add("serial")
    return [{k: v for k, v in row.items() if k not in skip}
            for row in events if not ignore_loss or row["type"] not in ("unknown", "restored")]


def position(row, key):
    return [float(row[key + "_" + axis]) for axis in "xyz"]


def physical(states, fixed, events, joints, desk, loss, cpu):
    require(len(states) == len(fixed) and len(joints) == 2*len(states), "Incomplete fixed stream")
    edges = dict(enter="touch", exit="separate", grab="grab", release="release")
    for field, label in edges.items():
        actual = [s["tick"] for s in states if s[field]]
        require(actual == [e["tick"] for e in events if e["type"] == label], ("Feedback mismatch", label))
    for name, offset in (("unknown", 0), ("restored", 1)):
        require([e["tick"] for e in events if e["type"] == name] == [n+offset for n in loss],
                ("Invalid recovery", name))
    release = [e for e in events if e["type"] == "release"]
    require([e["cancelled"] for e in release] == [False, True] and
            [e["owner"] for e in events if e["type"] == "ownership"] == ["timeline", "controller", "timeline"],
            "Unexpected release or handoff")
    require(sum(r["grab"] for r in states) == 2, "Incomplete pickups")
    for n, (s, intent, drive, grip) in enumerate(zip(states, fixed, joints[::2], joints[1::2], strict=True), 1):
        current = intent["right"]
        require(s["tick"] == intent["tick"] == s["requested"] == s["applied"] == s["feedback"] == n
                and s["generation"] == s["topology"] == 1 and s["device"] == int(not cpu)
                and 0 < s["received_ns"] <= s["applied_ns"] <= s["feedback_ns"],
                ("Foreign solver receipt", n))
        require(math.dist(current["position"], position(s, "target")) < 1e-6 and s["grip"] == current["grip"],
                ("Applied another pose", n))
        require(s["sampled"] and not s["cancelled"] and
                (s["hand_y"] >= desk["table"]["top"] + desk["hand"]["radius"] - .002),
                ("Missing or penetrating wrist body", n))
        require(int(drive["tick"]) == int(grip["tick"]) == n and drive["source"] == "handDrive"
                and grip["source"] == "grip" and int(grip["observed"]) == s["grabbed"],
                ("Stale grip force", n))
        if not s["grabbed"]:
            require(all(float(grip[x]) == 0 for x in ("fx", "fy", "fz", "tx", "ty", "tz")),
                    ("Grip force after release", n))
        if n in loss:
            before, after = states[n-2], states[n]
            require(s["capacity"] == 0 and s["pairs"] > 0 and not s["valid"] and s["status"] == 1
                    and not s["decoded"] and (cpu or s["required_bytes"] > 0)
                    and before["valid"] and after["valid"], ("Invalid overflow header", n))
            for row in (s, after):
                require(not any(row[flag] for flag in edges)
                        and row["grabbed"] == before["grabbed"] and row["table"] == before["table"],
                        ("Unknown state manufactured an edge", n))
        else:
            require(s["capacity"] == 0xffffffff and s["valid"] and s["status"] == 0
                    and s["decoded"] == s["pairs"], ("Invalid complete contact", n))
    top = desk["table"]["top"]
    locked = [s for s, command in zip(states, fixed) if command["right"]["owner"] == "controller"
              and s["target_y"] < top and s["table"] and s["valid"]]
    require(len(locked) >= 12 and all(s["hand_y"] - s["target_y"] > .05 and
            s["hand_y"] - top - desk["hand"]["radius"] < .012 for s in locked), "Blocked hand geometry")
    first = next(s["tick"] for s in states if s["grab"])
    require(any(s["exit"] for s in states[:first]) and
            any(s["grabbed"] and s["prop_y"] > desk["prop"]["at"][1]+.10 for s in states),
            "No clear path from obstruction to pickup")
    n = release[1]["tick"]
    require(fixed[n-1]["right"]["cancelled"] and states[n-1]["release"] and
            states[n+10]["prop_y"] < states[n-1]["prop_y"]-.02, "Detached object did not fall")
    return dict(held=sum(x["grabbed"] for x in states), blocked=len(locked),
                lowest=min(s["hand_y"] for s in states), highest=max(s["prop_y"] for s in states),
                drop=states[n-1]["prop_y"] - states[n+10]["prop_y"])


def presentation(folder, states, frames, stereo):
    views, actors = read(folder / "views.csv"), read(folder / "actors.csv")
    result = []
    for n, (frame, view, actor) in enumerate(zip(frames, views, actors, strict=True)):
        tick, version = int(frame["tick"]), int(frame["version"])
        require(int(frame["frame"]) == int(view["frame"]) == int(actor["frame"]) == n
                and int(view["tick"]) == int(actor["tick"]) == tick
                and int(view["version"]) == version == (1 << 40) + n
                and int(actor["epoch"]) == int(view["epoch"]) == int(frame["sim_generation"]) == 1
                and int(frame["sim_sequence"]) == tick+1 and view["presented"] == "1"
                and math.dist(position(view, "left_eye"), position(view, "right_eye")) > .03,
                ("Stale stereo observation", n))
        if tick:
            actual = states[tick-1]
            require(actual["valid"] == int(frame["valid"]) and actual["grabbed"] == int(frame["grabbed"]),
                    ("Display saw wrong solve", n, tick))
        if stereo:
            def image(suffix):
                path = folder / "eyes" / f"f{n:06d}{suffix}.png"
                return hashlib.sha256(path.read_bytes()).hexdigest()
            left, right = image(""), image("-right")
            require(left != right, ("Duplicated eye", n))
            result.append(dict(frame=n, tick=tick, version=version, left=left, right=right))
    if stereo:
        require(len(list((folder / "eyes").glob("*.png"))) == len(frames)*2, "Extra stereo images")
    return result


def verify_client(path, fixed, frames):
    commands = json.loads((path / "gestures.json").read_bytes())
    replies = json.loads((path / "replies.json").read_bytes())
    accepted = [reply["accepted"] for reply in replies if "accepted" in reply]
    require(accepted == [m["input"] for m in commands.values()] and
            [m["sequence"] for m in accepted] == list(range(1, len(accepted)+1)), "Stale input admitted")
    require([r["result"] for r in replies if r["result"] not in ("snapshot", "applied")] == ["stale", "unowned"],
            "No rejection during ownership changes")
    observed = []
    for reply in replies:
        sample = reply.get("status", {}).get("sample", {})
        solved = sample.get("solved")
        if not solved:
            continue
        frame = frames[sample["frame"]]
        require(int(frame["tick"]) == sample["tick"] and sample["snapshot"]["generation"] == reply["epoch"]
                and all(sample["raw"][key] == int(frame["sim_"+key]) for key in ("sequence", "world", "generation")),
                "Unrelated client feedback")
        require(0 < solved["firstTick"] <= solved["lastTick"] <= sample["tick"], "Invalid solve interval")
        for tick in (solved["firstTick"], solved["lastTick"]):
            command = fixed[tick-1]["right"]
            require(command["input"] == solved["input"] and command["grip"] == solved["pressed"]
                    and command["cancelled"] == solved["cancelled"], "Wrong solved input")
        if not observed or observed[-1] != solved["input"]:
            observed.append(solved["input"])
    require(observed == accepted and sum(s["right"]["cancelled"] for s in fixed) == 1, "Missed handoff")
    for command in commands.values():
        first = next(r["right"] for r in fixed if r["right"].get("input") == command["input"])
        require(math.dist(command["pose"]["position"], first["position"]) < 1e-6 and
                command["pose"]["pressed"] == first["grip"], "Pose changed before solve")
    return dict(accepted=len(accepted), replies=len(replies))


def reject_corruption(path, states, fixed, events, desk, loss):
    # Mutate copies only. A corrupt row must not disappear in aggregate counts.
    joints = read(path / "joints.csv")
    frames = read(path / "frames.csv")
    for target, index, change, expected in (
            (states, 0, dict(generation=2), "Foreign solver receipt"),
            (states, 1, dict(applied=1), "Foreign solver receipt"),
            (states, loss[0]-1, dict(decoded=1), "Invalid overflow header"),
            (states, loss[0]-1, dict(exit=1), "Feedback mismatch"),
            (states, loss[1]-1, dict(release=1), "Feedback mismatch"),
            (states, loss[1], dict(grabbed=0), "Unknown state manufactured an edge"),
            (joints, 1, dict(fx=1), "Grip force after release"),
            (events, next(i for i, e in enumerate(events) if e["type"] == "restored"),
             dict(type="unknown"), "Invalid recovery"),
            (frames, 1, dict(version=frames[0]["version"]), "Stale stereo observation")):
        altered = target.copy()
        altered[index] = dict(target[index], **change)
        try:
            if target is frames:
                presentation(path, states, altered, False)
            else:
                physical(altered if target is states else states, fixed, altered if target is events else events,
                         altered if target is joints else joints, desk, loss, False)
        except AssertionError as reason:
            if expected not in str(reason):
                raise
        else:
            raise AssertionError(("Missed damage", index, change))


def previous(root):
    source = root / "record"
    fixed = [x for x in rows(source / "input.jsonl") if x["kind"] == "fixed_input"]
    events = rows(source / "events.jsonl")
    for hz in (15, 120, 240):
        path = root / f"replayed-{hz}"
        again = [x for x in rows(path / "input.jsonl") if x["kind"] == "fixed_input"]
        require([(x["tick"], x["right"]) for x in fixed] == [(x["tick"], x["right"]) for x in again]
                and timeline(events) == timeline(rows(path / "events.jsonl")), ("Previous input drift", hz))
    return dict(steps=len(fixed), events=len(events), commands=sum(e["commands"] for e in events),
                sha256={name: hashlib.sha256((source / name).read_bytes()).hexdigest()
                        for name in ("input.jsonl", "events.jsonl")})


def inspect(root, capture=False):
    desk = json.loads((root / "live.ir.json").read_bytes())["world"]["physics"]
    result, controls = {}, {}
    raw = root / "record"
    live_states = solver_rows(raw)
    loss = [s["tick"] for s in live_states if not s["capacity"]]
    require(len(loss) == 2 and live_states[loss[0]-1]["table"] and
            live_states[loss[1]-1]["grabbed"], "Did not constrain both table and active grip")
    live_inputs = [s for s in rows(raw / "input.jsonl") if s["kind"] == "fixed_input"]
    live_events = rows(raw / "events.jsonl")
    client = verify_client(raw, live_inputs, read(raw / "frames.csv"))
    for name in ("record", "valid", "reduced", "slow", "fast", "cpu-valid", "cpu"):
        folder = root / name
        states = solver_rows(folder)
        fixed = [s for s in rows(folder / "input.jsonl") if s["kind"] == "fixed_input"]
        controls_only = name.endswith("valid")
        faults = [] if controls_only else loss
        cpu = name.startswith("cpu")
        require([s["right"] for s in fixed] == [s["right"] for s in live_inputs], ("Fixed input drift", name))
        events = rows(folder / "events.jsonl")
        if not cpu:
            require(timeline(events, controls_only) == timeline(live_events, controls_only),
                    ("Changed events", name))
        require([e["serial"] for e in events] == list(range(1, len(events)+1)), "Missing event")
        frames = read(folder / "frames.csv")
        report = physical(states, fixed, events, read(folder / "joints.csv"), desk, faults, cpu)
        pairs = presentation(folder, states, frames, name not in ("slow", "fast"))
        if pairs:
            manifest = folder / "stereo.json"
            if capture:
                save(manifest, pairs)
            else:
                require(json.loads(manifest.read_bytes()) == pairs, ("Modified stereo pairs", name))
        log = (folder / "player.log").read_text(encoding="utf8")
        # At live shutdown the writer may have retired another step after
        # the last display. Player totals describe that last shown publication.
        # Probe, step trace, joints and recorded controls cover all solved steps.
        shown = int(frames[-1]["tick"]) if name == "record" else len(states)
        if name == "record":
            require(0 < shown <= len(states) and f"realtime_trace steps={len(states)} overflow=0" in log,
                    ("Incomplete realtime trace", shown, len(states), log[-1100:]))
        require(re.search(rf"^physics steps={shown} grabs=2 releases=2 .* missing={len(faults)} "
                          r".* errors=0 warnings=0 ", log, re.M)
                and "Vulkan errors=0 warnings=0" in log and "dropped_events=0" in log
                and f"contact_probe ticks={len(states)} " in log and f"presented={len(frames)} " in log,
                ("Wrong player outcome", name, shown, len(states), log[-1100:]))
        result[name] = dict(report, steps=len(states), frames=len(frames), pairs=len(pairs), events=len(events),
                            invalid=[states[n-1] for n in faults])
        if not cpu:
            require(reduce_state(states, controls_only) == reduce_state(live_states, controls_only),
                    ("Solver drift", name))
        if controls_only:
            controls[cpu] = (states, pairs, events, folder)
        if name in ("reduced", "cpu"):
            old, images, edges, reference = controls[cpu]
            require(reduce_state(old, True) == reduce_state(states, True) and images == pairs
                    and timeline(edges, True) == timeline(events, True), ("Invalid contact changed state", name))
            for filename in ("actors.csv", "joints.csv"):
                require((reference / filename).read_bytes() == (folder / filename).read_bytes(),
                        ("Pose or reaction drift", name, filename))
    reject_corruption(raw, live_states, live_inputs, live_events, desk, loss)
    report = dict(loss=loss, client=client, cases=result)
    if (root / "prior").exists():
        report["previous"] = previous(root / "prior")
    return report


def check(player, node, root, prior=None):
    source = live(player, node, root)
    scene = take(node, root, source / "input.jsonl", "replay")
    samples = solver_rows(source)
    limited = ",".join(str(s["tick"]) for s in samples if not s["capacity"])
    for label, hz, options in (("valid", 120, ()), ("reduced", 120, ()), ("slow", 15, ()),
                               ("fast", 240, ("--pipeline-simulation", "--parallel-frame")),
                               ("cpu-valid", 120, ("--cpu",)), ("cpu", 120, ("--cpu",))):
        replay(player, scene, root / label, len(samples), hz, None if label.endswith("valid") else limited,
               options, 4 if label == "fast" else 0, hz == 120)
    if prior:
        target = root / "prior" / "record"
        target.mkdir(parents=True)
        for filename in ("input.jsonl", "events.jsonl"):
            (target / filename).write_bytes((prior / filename).read_bytes())
        replay_previous(player, node, target.parent,
                        [r for r in rows(target / "input.jsonl") if r["kind"] == "fixed_input"],
                        rows(target / "events.jsonl"))
        for filename in ("input.jsonl", "events.jsonl"):
            require((target / filename).read_bytes() == (prior / filename).read_bytes(), "Prior log changed")
    report = inspect(root, capture=True)
    save(root / "report.json", report)
    print("Verified contact recovery", limited, "steps", len(samples),
          "stereo pairs", sum(row["pairs"] for row in report["cases"].values()), flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--player", type=Path)
    mode.add_argument("--review", type=Path, help="Review a complete capture without changing it")
    parser.add_argument("--prior", type=Path, help="Also replay input.jsonl and events.jsonl from this directory")
    parser.add_argument("--node", default="node")
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    if args.review:
        if args.out or args.prior:
            parser.error("Review expects a capture directory only")
        report = inspect(args.review)
        require(report == json.loads((args.review / "report.json").read_bytes()), "Modified capture")
        print("Verified contact capture", report["loss"], report.get("previous", {}))
    elif args.out:
        args.out.mkdir(parents=True)
        check(args.player.resolve(), args.node, args.out.resolve(), args.prior)
    else:
        with tempfile.TemporaryDirectory(prefix="studio-contacts-") as folder:
            check(args.player.resolve(), args.node, Path(folder), args.prior)
