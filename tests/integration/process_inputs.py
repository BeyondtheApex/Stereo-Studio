"""Exercise one registered process client across presentation, independent physics and TS replay."""
import argparse
import json
from pathlib import Path
import re
import tempfile

from control_ipc import Client, ROOT, call, require, run


def rows(file):
    return [json.loads(line) for line in file.read_text(encoding="utf-8").splitlines()]


def take(node, folder, trace, tag):
    ir = folder / (tag + ".ir.json")
    call(node, "authoring/build.mjs", "tests/runtime/ProcessTake.ts", "--asset", f"take={trace}", "--out", ir)
    return ir


def live(player, node, folder):
    blank = folder / "empty.jsonl"
    blank.write_text("", encoding="utf-8")
    scene = take(node, folder, blank, "live")
    replies, accepted = [], []

    def expect(x, status="applied"):
        require(x["result"] == status, x)
        replies.append(x)
        return x

    def status(c):
        return expect(c.request("status"), "snapshot")

    def until(c, check):
        for _ in range(70):
            r = status(c)
            sample = r["status"].get("sample", {})
            if check(sample):
                return r
        raise AssertionError(("No matching input feedback", sample))

    def acknowledged(c, ref, pressed, cancelled=False):
        def applied(sample):
            result = sample.get("solved", {})
            return (result.get("input") == ref and result["pressed"] == pressed and
                    result["cancelled"] == cancelled)
        return until(c, applied)

    def controls(channel, _proc):
        with Client(channel, timeout=12) as c:
            start = until(c, lambda sample: sample.get("tick", 0) > 0)
            epoch = start["epoch"]
            devices = c.sources()
            require(len(devices) == len({d["source"] for d in devices}), devices)
            channels = {d["channel"]: d["source"] for d in devices if d["writable"] and d["provider"] == "process"}
            require(set(channels) == {"left", "right", "camera"}, devices)
            right = channels["right"]
            for src in (right, channels["left"]):
                expect(c.request("claim", source=src, epoch=epoch, ttlMs=1000))
            def send(c, src, stamp, ttl, x, pressed):
                response = expect(c.request("pose", source=src, epoch=epoch, ttlMs=ttl, sampleUs=stamp,
                                            pose=dict(position=[x, 1.163, .32], rotation=[0, 0, 0, 1], pressed=pressed)))
                accepted.append(response["accepted"])
                return accepted[-1]
            stamp = status(c)["clockUs"]
            # The same offsets as a 91/98 ms press received at 100 ms,
            # this time with a real process and an already elapsed lease.
            # Neither stale level may get a sequence or enter the fixed log.
            for age, down in ((9000, True), (2000, False)):
                rejected = expect(c.request("pose", source=right, epoch=epoch, ttlMs=1, sampleUs=stamp-age,
                                           pose=dict(position=[-.27, 1.163, .32], pressed=down)), "expired")
                require("accepted" not in rejected and rejected["clockUs"] >= stamp, "Accepted expired input")
                print("late", stamp-age, "received by", rejected["clockUs"], rejected["result"], flush=True)
            stamp = status(c)["clockUs"]
            left = send(c, channels["left"], stamp, 1200, .23, False)
            press = send(c, right, stamp, 1200, -.27, True)
            delivered = acknowledged(c, press, True)
            sample = delivered["status"]["sample"]
            require(sample["left"] == left and sample["right"] == press and
                    sample["solved"]["firstTick"] <= sample["tick"], delivered)
            # Duplicates have no second receipt. Under burst delivery the
            # newest level wins, while a release survives one solver tick.
            stamp = delivered["clockUs"]
            def packet(index, down):
                return c.message("pose", source=right, epoch=epoch, sampleUs=stamp+index, ttlMs=1200,
                                 pose=dict(position=[-.26+index*.01, 1.17, .32], pressed=down))
            burst = [packet(i, i != 0) for i in range(5)]
            c.write(b"".join(burst) + burst[-1])
            for _ in burst:
                accepted.append(expect(c.read())["accepted"])
            expect(c.read(), "duplicate")
            last = accepted[-1]
            held = acknowledged(c, last, True)
            expect(c.request("pose", source=right, epoch=epoch, sampleUs=stamp, ttlMs=1200,
                             pose=dict(position=[0, 1, 0], pressed=True)), "stale")
            released = send(c, right, held["clockUs"], 1500, -.20, False)
            acknowledged(c, released, False)
            expiring = send(c, right, status(c)["clockUs"], 170, -.22, True)
            acknowledged(c, expiring, True)
            acknowledged(c, expiring, False, True)
            require(not expect(c.request("source", source=right), "snapshot")["source"]["claimed"], "Late lease")
            expect(c.request("claim", source=right, epoch=epoch, ttlMs=1000))
            detached = send(c, right, status(c)["clockUs"], 1200, -.23, True)
            acknowledged(c, detached, True)
        with Client(channel) as c:
            switched = acknowledged(c, detached, False, True)
            require("right" not in switched["status"]["sample"], "Disconnected pose retained")
            expect(c.request("pose", source=right, epoch=epoch, ttlMs=1000, sampleUs=switched["clockUs"],
                             pose=dict(position=[0, 1, 0], pressed=True)), "unowned")
            until(c, lambda x: x["tick"] > switched["status"]["sample"]["tick"]+3)

    path = folder / "record"
    frames, views, log = run(player, scene, path, 225, controls, "--input-log", path / "input.jsonl",
                             "--events", path / "events.jsonl", "--capture", path / "photos", "--photo-hz", "15")
    proof = path / "replies.json"
    proof.write_text(json.dumps(replies), encoding="utf-8")
    call(node, "-e", """
        const {checkRuntimeReply:check}=require('./authoring/generated/checks.cjs')
        for(const r of JSON.parse(require('fs').readFileSync(process.argv[1],'utf8')))
            if(!check(r))throw Error(JSON.stringify(check.errors))
    """, proof)
    trace = rows(path / "input.jsonl")
    fixed = [r for r in trace if r["kind"] == "fixed_input"]
    displayed = [r for r in trace if r["kind"] == "input"]
    require(len(displayed) == len(frames) and len(fixed) > 80 and
            all(r.get("independent") and r["tick"] == n+1 for n, r in enumerate(fixed)), "Incomplete time domains")
    require(sum(bool(r["right"]["cancelled"]) for r in fixed) == 2, "Expiry or disconnect not released exactly once")
    right = [r for r in accepted if r["source"] == accepted[1]["source"]]
    require([r["sequence"] for r in right] == list(range(1, 1+len(right))), "Duplicate sample admitted")
    first, burst = right[0], right[5]
    first_use = next(i for i, r in enumerate(fixed) if r["right"].get("input") == first)
    last_use = next(i for i, r in enumerate(fixed) if r["right"].get("input") == burst and r["right"]["grip"])
    require(any(not x["right"]["grip"] for x in fixed[first_use+1:last_use]), "Burst dropped release")
    for reply in replies:
        snap = reply.get("status", {}).get("sample")
        if not snap:
            continue
        n = snap["frame"]
        frame = frames[n]
        require(snap["tick"] == int(frame["tick"]) == int(views[n]["tick"]) and
                snap["snapshot"]["generation"] == reply["epoch"] == int(views[n]["epoch"]) and
                snap["raw"]["world"] == int(frame["sim_world"]) and
                snap["raw"]["generation"] == int(frame["sim_generation"]) and
                snap["raw"]["sequence"] == int(frame["sim_sequence"]), ("Foreign version", reply))
        for side in ("right", "left"):
            require(snap.get(side) == displayed[n][side].get("input"), ("Display receipt", reply))
        found = snap.get("solved")
        if not found:
            continue
        require(0 < found["firstTick"] <= found["lastTick"] <= snap["tick"], ("Solver interval", reply))
        for tick in {found["firstTick"], found["lastTick"]}:
            actual = fixed[tick-1]["right"]
            require(actual.get("input") == found["input"] and actual["grip"] == found["pressed"] and
                    actual["cancelled"] == found["cancelled"], ("Solver feedback", actual, reply))
    photos = rows(next((path/"photos").rglob("manifest.jsonl")))
    deadlines = re.search(r"camera_clock requests=(\d+) periodic=(\d+).*skipped=(\d+)", log)
    require(deadlines is not None, log)
    issued, periodic, skipped = map(int, deadlines.groups())
    require(len(photos) == issued == periodic and issued+skipped == 1+int(15*(displayed[-1]["transport"]+1e-8)),
            ("Unaccounted exposure", issued, skipped, len(photos)))
    due = 0
    for photo in photos:
        n = photo["frame"]
        timing = photo["timing"]
        t = displayed[n]["transport"]
        require(photo["status"] == "written" and photo["layers"] == 2 and
                timing["physicsTick"] == int(views[n]["tick"]) and timing["sampleSeconds"] == t and
                int(views[n]["version"]) == photo["version"] and t+1e-8 >= due/15,
                ("Capture sampled another version", photo))
        due = int(15*(t+1e-8))+1
    print("camera", issued, "written", skipped, "skipped")
    print("live", len(displayed), "displays", len(fixed), "steps", len(accepted), "samples", len(replies), "replies")
    return fixed, rows(path/"events.jsonl"), log


def replay(player, node, folder, fixed, events):
    trace = folder / "record/input.jsonl"
    ir = take(node, folder, trace, "replay")
    for hz, workers, flags in ((15, 0, []), (120, 2, ["--pipeline-simulation"]),
                               (240, 4, ["--parallel-frame", "--pipeline-simulation"])):
        path = folder / f"replayed-{hz}"
        path.mkdir()
        # A display need not coincide with the last recorded solve. Close
        # the entire interval without either dropping or inventing input.
        ticks = len(fixed)
        samples = (ticks*hz+119)//120
        log = call(player, "--headless", "--program", ir, "--preset", "fixed", "--time", 0,
                   "--until", ticks/120, "--rate", 120, "--fps", hz, "--size", "320x180",
                   "--shadow", 256, "--workers", workers, *flags, "--interpolate-physics",
                   "--validate", "--no-capture", "--input-log", path/"input.jsonl", "--events", path/"events.jsonl")
        (path/"player.log").write_text(log, encoding="utf-8")
        require("Vulkan errors=0 warnings=0" in log and "dropped_events=0" in log and
                f"interval_end tick={ticks} completed={ticks} " in log and f"presented={samples} " in log, log)
        again = [r for r in rows(path/"input.jsonl") if r["kind"] == "fixed_input"]
        require(len(again) == ticks, ("Lost replay step", hz, len(again), ticks))
        for original, played in zip(fixed, again, strict=True):
            require(played["tick"] == original["tick"] and played["right"] == original["right"],
                    ("Changed solver input", hz, original, played))
        def transitions(items):
            return [{k: v for k, v in e.items() if k not in ("frame", "sampleTick")}
                    for e in items]
        a, b = transitions(events), transitions(rows(path/"events.jsonl"))
        count = sum(e["commands"] for e in a)
        require(a == b and count >= 6, ("Replayed events", hz, a, b))
        print("replayed", hz, "Hz", len(again), "identical inputs", len(a), "events", count, "commands")

    source = json.loads(ir.read_text(encoding="utf8"))
    data = source["sequence"]["inputTake"]
    require(data["ticks"] == len(fixed) and data["rate"] == 120, "Recording metadata")
    call(player, "--headless", "--program", ir, "--preset", "fixed", "--rate", 60, "--frames", 1,
         error="recorded rate")
    first = data["observations"][0]
    first["tick"] = 1
    invalid = folder/"rejected.ir.json"
    invalid.write_text(json.dumps(source), encoding="utf-8")
    call(player, "--headless", "--program", invalid, "--preset", "fixed", "--rate", 120, "--frames", 1,
         error="initial observation")
    # The TS path must also reject a missing or duplicated step before
    # publishing a candidate. Other clock domains can interleave freely.
    damaged = folder/"damaged.jsonl"
    step = next(r for r in reversed(rows(trace)) if r["kind"] == "fixed_input")
    damaged.write_text(trace.read_text(encoding="utf-8")+json.dumps(step)+"\n", encoding="utf-8")
    call(node, "authoring/build.mjs", "tests/runtime/ProcessTake.ts", "--asset", f"take={damaged}",
         "--out", folder/"invalid.ir.json", error="duplicate independent solver input")


def check(player, node, folder):
    fixed, events, log = live(player, node, folder)
    replay(player, node, folder, fixed, events)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--player", required=True, type=Path)
    parser.add_argument("--node", default="node")
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    if args.out:
        args.out.mkdir(parents=True)
        check(args.player.resolve(), args.node, args.out.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="studio-input-") as tmp:
            check(args.player.resolve(), args.node, Path(tmp))
