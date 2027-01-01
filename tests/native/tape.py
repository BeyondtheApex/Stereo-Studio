"""Replay a real external project's typed control admissions without a pipe."""
import argparse
import csv
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import uuid

from ports import Client, HERE, ROOT, require
from records import digest, eyes

sys.path.insert(0, str(ROOT/"tests/bundle"))
from relocate import isolated_environment


def live(channel, shutters=False):
    replies = []

    def check(r, result="snapshot"):
        require(r["result"] == result, (r, result))
        replies.append(r)
        return r

    def committed(client, response):
        for _ in range(25):
            r = client.receipt(epoch, response["receipt"]["ticket"])
            if r["result"] != "queued":
                return check(r, "applied")["receipt"]
        raise AssertionError("Command was never consumed")

    with Client(channel, timeout=20) as client:
        epoch, ports = client.ports()
        channel_id = ports["meters.set"]["port"]
        receipt = committed(client, check(client.send(epoch, ports["meters.set"], struct.pack("<II", 17, 0)), "queued"))
        entity = check(client.request("port", epoch=epoch, port=ports["meters.level"]["port"],
                                      row=0))["port"]["value"]["entity"]

        def send(value):
            return client.message("send", port=channel_id, epoch=epoch, ttlMs=2000,
                                  value=dict(words=[value]+[0]*(client.width-1), entity=entity))
        # The transport should reject the second copy before the owner sees it.
        same = False
        for _ in range(3):
            first = send(8)
            client.write(first+first+send(19)+send(27)+send(35))
            issued = [check(client.read(), status) for status in ("queued", "duplicate", "queued", "queued", "queued")]
            applied = [committed(client, r) for r in issued if r["result"] == "queued"]
            require([r["sequence"] for r in applied] == list(range(applied[0]["sequence"], applied[0]["sequence"]+4)),
                    "Redelivery changed sequence")
            same = len({r["frame"] for r in applied}) < 4
            if same:
                break
        require(same, "No shared command boundary")
        check(client.request("send", port=channel_id, epoch=epoch, ttlMs=1, sampleUs=0,
                             value=dict(words=[0]*client.width)), "expired")
        check(client.request("send", port=channel_id, epoch=epoch, ttlMs=1000,
                             value=dict(words=[1]*client.width)), "invalid")
        bad = [entity[0], entity[1] ^ 1]
        stale = check(client.send(epoch, ports["meters.set"], struct.pack("<II", 99, 0), entity=bad), "queued")
        check(client.receipt(epoch, stale["receipt"]["ticket"]), "stale")
        check(client.request("reload"), "disabled")
        # Resolve logical channels, then advance through an actual fixed-step
        # press. Repeating a sample with a fresh RPC id must not apply twice.
        channels = {d["channel"]: d["source"] for d in client.sources() if d["writable"] and d["provider"] == "process"}
        left, right = channels["left"], channels["right"]
        for source in (left, right):
            check(client.request("claim", epoch=epoch, source=source, ttlMs=5000), "applied")
        stamp = check(client.request("status"))["clockUs"]

        def pose(source, down, at, expected="applied"):
            return check(client.request("pose", epoch=epoch, source=source, ttlMs=5000, sampleUs=at,
                                        pose=dict(position=[-.27 if source == right else .23, 1.163, .32],
                                                  rotation=[0, 0, 0, 1], pressed=down)), expected)

        off = pose(left, False, stamp)["accepted"]
        grip = pose(right, True, stamp)["accepted"]
        pose(right, False, stamp, "stale")

        def solved(ref, down):
            for _ in range(25):
                status = check(client.request("status"))
                sample = status["status"]["sample"]
                observed = sample.get("solved", {})
                if observed.get("input") == ref and observed["pressed"] == down:
                    require(sample["left"] == off and sample["right"] == ref and
                            observed["firstTick"] <= sample["tick"], "Command and solved pose diverged")
                    return status["clockUs"]
            raise AssertionError(("No solved pose", ref, sample))

        release = pose(right, False, solved(grip, True))["accepted"]
        solved(release, False)
        check(client.request("pause"), "applied")
        owner = check(client.request("claim", epoch=epoch, ttlMs=5000), "applied")
        check(client.request("camera", epoch=epoch, ttlMs=5000, sampleUs=owner["clockUs"],
                             camera=dict(yawRadians=.125, pitchRadians=.02, zoom=1, exposureEv=.2)), "applied")
        status = check(client.request("status"))["status"]
        require(status["cameraOwned"], "No lease")
        if shutters:
            require(status["captureEnabled"], "Mixed project lost its unqualified shutter")
            check(client.request("capture"), "queued")
            check(client.request("status"))  # Wait for the edge before disconnecting.

    with Client(channel, timeout=8) as client:
        # A paused indexed player can present several hundred samples while
        # the controller waits on individual replies. Submit this ordered
        # group in one pipe write without assuming a single consuming tick.
        client.write(client.message("status") + client.message("source", source=left) +
                     client.message("source", source=right) +
                     client.message("receipt", epoch=epoch, ticket=receipt["ticket"]) +
                     client.message("release", epoch=epoch) + client.message("restart") + client.message("play"))
        status = check(client.read())["status"]
        require(status["paused"] and not status["cameraOwned"], "Pause or lease changed after disconnect")
        for source in (left, right):
            state = check(client.read())["source"]
            require(state["source"] == source and not state["claimed"], "Pose lease survived disconnect")
        check(client.read(), "stale")
        check(client.read(), "unowned")
        check(client.read(), "queued")
        check(client.read(), "applied")
        old = epoch
        for _ in range(25):
            status = check(client.request("status"))
            if status["epoch"] != old:
                break
        require(status["epoch"] == old+1, "No restart")
        check(client.send(old, ports["meters.set"], struct.pack("<II", 33, 0)), "stale")
        epoch, ports = client.ports()
        require(not ports["meters.total"]["count"], "Resource survived restart")
        first = committed(client, check(client.send(epoch, ports["meters.set"], struct.pack("<II", 27, 0)), "queued"))
        require(first["sequence"] == 1 and first["ticket"] > receipt["ticket"], "Tickets reused at reset")
    return replies


def same(run, replay, take):
    frames = take["frames"]
    require(len(frames) == take["context"]["frames"], "Frame count")
    for name in ("frames.csv", "views.csv"):
        def read(root):
            with (root/name).open(encoding="utf8") as f:
                rows = list(csv.DictReader(f))
            require(rows, "Empty "+name)
            if name == "views.csv":
                return rows
            fields = [k for k in rows[0] if not k.endswith(("_ms", "_ns", "_workers")) and
                      k not in ("gpu_start_ticks", "gpu_end_ticks")]
            require(len(fields) >= 100, fields)
            require(len(rows) == len(frames) and all(int(row["frame"]) == step["frame"] and
                    int(row["tick"]) == step["tick"] and int(row["version"]) >> 40 == step["generation"]
                    for row, step in zip(rows, frames)), "Clock, generation or receipt mismatch")
            return [tuple(r[key] for key in fields) for r in rows]
        require(read(run) == read(replay), "World or stereo matrices diverged in "+name)

    for table in ("actors.csv", "events.jsonl", "input.jsonl"):
        require(digest(run/table) == digest(replay/table), "Divergent "+table)

    controls = [json.loads(line) for line in (run/"input.jsonl").read_bytes().splitlines()]
    solved = [row for row in controls if row["kind"] == "fixed_input"]
    poses = [r for r in take["requests"] if r["command"]["op"] == "pose" and r.get("accepted")]
    require(len(poses) == 3, "A repeated pose acquired a sequence")
    for record in poses[1:]:
        require(any(row["right"].get("input") == record["accepted"] and
                    row["right"]["grip"] == record["command"]["pose"]["pressed"] for row in solved),
                "Gesture did not reach the simulation")

    def trace(root):
        return [dict((k, int(v)) for k, v in (item.split("=") for item in line.split()[1:]))
                for line in (root/"session.log").read_text(encoding="utf8").splitlines()
                if line.startswith("gpu_records ")]
    live_rows, replay_rows = trace(run), trace(replay)
    require(len(live_rows) == len(replay_rows) == len(frames), "Missing device records")
    offset, epoch, sequence, stamp = 0, 0, 0, 0
    for i, (a, b, f) in enumerate(zip(live_rows, replay_rows, frames, strict=True)):
        # Process-local world IDs are not replay identifiers.
        for row in (a, b):
            require(row.pop("world") > 0, row)
        require(a == b, (i, a, b))
        if f["generation"] != epoch:
            epoch, sequence, stamp = f["generation"], 0, 0
        count = f["requests"]
        delivered = [r for r in take["requests"][offset:offset+count] if r.get("delivered") == "applied"]
        offset += count
        if delivered:
            sequence += 1  # the example produces one aggregate per accepted batch
            last = delivered[-1]
            stamp = last["command"].get("sampleUs", last["receivedUs"])*1000
        require(a["frame"] == i and a["sequence"] == sequence and a["generation"] == epoch and
                a["sample_ns"] == stamp, (i, a, sequence, stamp))
    require(offset == len(take["requests"]) and epoch == 2, "Incomplete generation stream")

    def layers(p):
        folder = p/"layers"
        require(len(list(folder.glob("*.png"))) == len(frames)*2, "Missing stereo layers")
        return [eyes(folder, i) for i in range(len(frames))]
    reference, copy_layers = layers(run), layers(replay)
    require(reference == copy_layers, "Command replay image mismatch")
    require(all(left != right for left, right in reference) and
            len(set(left for left, _ in reference)) > 3, "Inconclusive image pair")
    return reference


def reject(host, root, record, replay, args):
    reasons = []

    def rejected(source, expected, *, module=None, retime=False, **overrides):
        request = json.loads((source/"launch.json").read_bytes())
        if retime:
            flash = next(s for s in request["events"]["sources"] if s["name"] == "flash")
            flash["frames"][-1] -= 1
        for name, value in overrides.items():
            request["options"]["--"+name.replace("_", "-")] = {"cli": value}
        if "command_replay" in overrides:
            # Preserve parser/semantic rejection coverage behind the receipt hash.
            request["commandReplaySha256"] = digest(Path(overrides["command_replay"]))
        if module:
            target = Path(request["project"])/module.name
            shutil.copyfile(module, target)
            request["modules"] = [{"file": target.name, "sha256": digest(target)}]
        test = root/"bad.json"
        test.write_text(json.dumps(request), encoding="utf8")
        result = subprocess.run([host, "--check", test], cwd=root, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=12)
        require(result.returncode and expected.encode() in result.stdout and
                b"start extent=" not in result.stdout and b"device=" not in result.stdout, result.stdout)
        reasons.append(expected)

    rejected(replay, "live endpoint", ipc="second")
    rejected(replay, "Choose one command tape", command_log="other.json")
    rejected(replay, "indexed --headless", watch=True)
    rejected(replay, "Diagnostic paths", metrics=str(record/"commands.json"))
    rejected(replay, "fixed clock", preset="live")
    rejected(replay, "clocks or playback", fps="91")
    rejected(replay, "clocks or playback", size="640x360")
    if args.shutters:
        rejected(replay, "clocks or playback", retime=True)
        rejected(replay, "clocks or playback", photo_every="9999")
    rejected(record, "frame budget", frames="65537", command_log="blocked.json")
    source = record/"commands.json"
    original = source.read_bytes()
    rejected(record, "already exists", command_log=str(source))
    require(source.read_bytes() == original, "Existing command take was overwritten")
    bad = root/"malformed.json"
    bad.write_bytes(b'{"version":1,'+original[1:])
    rejected(replay, "Duplicate command tape field", command_replay=str(bad))
    bad.write_bytes(original+b'\0{}')
    rejected(replay, "zero byte", command_replay=str(bad))
    bad.write_text('['*10+'1'+']'*10, encoding="utf8")
    rejected(replay, "Command tape too deep", command_replay=str(bad))
    bad.write_text(json.dumps(dict(json.loads(original), version=2)), encoding="utf8")
    rejected(replay, "version", command_replay=str(bad))
    too_late = json.loads(original)
    first = too_late["requests"][0]
    first["receivedUs"] = first["admitted"]["clockUs"] + 1
    bad.write_text(json.dumps(too_late), encoding="utf8")
    rejected(replay, "admission time", command_replay=str(bad))
    with bad.open("wb") as f:
        f.truncate(32*1024*1024+1)
    rejected(replay, "oversized file", command_replay=str(bad))
    bad.unlink()
    rejected(record, "external device", module=args.device, command_log="blocked.json")
    rejected(record, "live-only", module=args.coordinates, command_log="blocked.json")
    require(not (root/"blocked.json").exists(), "Invalid admission wrote output")
    return reasons


def run(args, root):
    host = args.host.resolve(strict=True)
    project = root/"source"
    project.mkdir()
    if args.shutters:
        shutil.copyfile(HERE/"ports.ts", project/"ports.ts")
        shutil.copyfile(HERE/"shutters.ts", project/"project.ts")
    else:
        shutil.copyfile(HERE/"ports.ts", project/"project.ts")
    for name in ("relay", "aggregate"):
        shutil.copyfile(getattr(args, name), project/(name+".dll"))
    scene = "tests/native/recorded-shutters.ts" if args.shutters else "tests/native/records.ts"
    subprocess.run([args.node, ROOT/"authoring/build.mjs", scene, "--out", project/"base.ir.json"],
                   cwd=ROOT, timeout=60, check=True)
    channel = "commands-"+uuid.uuid4().hex
    record, replay = root/"live", root/"offline"
    journal = record/"commands.json"

    def prepare(source, dest, *values):
        capture = () if args.shutters else ("--no-capture",)
        flags = [v for spec in ("--preset=standard", "--sequence=layers", "--actors=actors.csv",
                                "--events=events.jsonl", "--input-log=input.jsonl", *capture, "--frames=512", *values)
                 for v in ("--set", spec)]
        subprocess.run([args.node, ROOT/"tools/launcher/launch.mjs", source/"project.ts",
                        "--bin", host.parent, *flags, "--out", dest, "--prepare"],
                       cwd=ROOT, timeout=50, check=True)

    def play(folder, active):
        log = folder/"session.log"
        env = dict(os.environ if active else isolated_environment(), STUDIO_GPU_TRACE="1", VK_LAYER_VALIDATE_SYNC="1")
        if "VK_ADD_LAYER_PATH" in os.environ:
            env["VK_ADD_LAYER_PATH"] = os.environ["VK_ADD_LAYER_PATH"]
        try:
            with log.open("wb") as output, subprocess.Popen([host, folder/"launch.json"], stdout=output,
                    stderr=subprocess.STDOUT, cwd=root, env=env) as proc:
                try:
                    replies = live(channel, args.shutters) if active else []
                    require(proc.wait(timeout=40) == 0, proc.returncode)
                finally:
                    if proc.poll() is None:
                        proc.kill()
        except BaseException:
            print(log.read_text(encoding="utf8", errors="replace")[-3200:])
            raise
        text = log.read_text(encoding="utf8")
        require("Vulkan errors=0 warnings=0" in text and "failed=0" in text and
                "command_tape mode="+("record" if active else "replay") in text, text[-2000:])
        return replies

    prepare(project, record, "--ipc="+channel, "--command-log=commands.json")
    replies = play(record, True)
    take = json.loads(journal.read_bytes())
    (root/"replies.json").write_text(json.dumps(replies), encoding="utf8")
    require(all(sum(r.get("delivered") == code for r in take["requests"]) >= 1 for code in ("applied", "stale")),
            "Missing final delivery receipts")
    require(len({r["connection"] for r in take["requests"]}) == 2 and
            any(r["result"] == "expired" for r in take["requests"]) and
            any(r["result"] == "duplicate" for r in replies), "Missing reconnect, TTL or duplicate")
    require(all(r["result"] != "duplicate" for r in take["requests"]), "Pipe duplicate reached owner")
    require(take["context"]["program"]["sha256"] == digest(project/"base.ir.json") and
            [r["sha256"] for r in take["context"]["modules"]] ==
            [digest(project/n) for n in ("aggregate.dll", "relay.dll")], "Wrong file identity")
    subprocess.run([args.node, "-e", """
        const {checkCommandTake:check}=require('./authoring/generated/checks.cjs');
        const take=JSON.parse(require('fs').readFileSync(process.argv[1],'utf8'));
        if(!check(take))throw Error(JSON.stringify(check.errors));
        take.requests[0].command.value.words.push(0);
        if(check(take))throw Error('Oversized payload accepted');
    """, journal], cwd=ROOT, check=True, timeout=15)
    clone = root/"relocated \u6a21\u5757"
    shutil.copytree(project, clone)
    prepare(clone, replay, "--command-replay="+str(journal))
    require(json.loads((replay/"launch.json").read_bytes())["commandReplaySha256"] == digest(journal),
            "Prepared replay omitted the selected tape identity")
    play(replay, False)
    layers = same(record, replay, take)
    reasons = reject(host, root, record, replay, args)
    summary = dict(host=digest(host), journal=digest(journal), rejected=reasons, frames=len(take["frames"]),
                   requests=len(take["requests"]), layers=layers)
    if args.shutters:
        from shutter_replay import verify
        summary["shutters"] = verify(record, replay, take, args.decode)
    (root/"verified.json").write_text(json.dumps(summary, indent=2), encoding="utf8")
    print("Exact command replay", summary["requests"], "requests", 2*len(layers), "stereo layers")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for key in ("host", "relay", "aggregate", "device", "coordinates"):
        parser.add_argument("--"+key, type=Path, required=True)
    parser.add_argument("--node", default="node")
    parser.add_argument("--shutters", action="store_true")
    parser.add_argument("--decode", action="store_true")
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    if args.out:
        args.out.mkdir(parents=True)
        run(args, args.out.resolve())
    else:
        with tempfile.TemporaryDirectory() as temp:
            run(args, Path(temp))
