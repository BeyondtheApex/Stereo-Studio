"""Two independent Vulkan producers into a TS project's ordinary resource port."""
import argparse
from collections import Counter
from contextlib import ExitStack
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import uuid

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path[:0] = [str(ROOT/"tools"), str(ROOT/"tests/gpu")]
from control import Client
from process_exchange import inherited, line, start
from records import reference, require, eyes, digest, fixed_geometry


def command(child, text):
    child.stdin.write(text.encode("ascii")+b"\n")
    child.stdin.flush()


def interact(name, writers, mixed, burst):
    issued, receipts, host = [], [], []
    with Client(name, timeout=20) as client:
        epoch, ports = client.ports()
        public = ports["meters.total"]
        require(not public["readable"] and not public["writable"] and public["capacity"] == 3 and
                public["format"] == "totals.u32x4" and public["count"] == 0 and public["deviceSlots"] == 2 and
                "lease" not in public, public)

        def check(slot, point, state, pulse=False):
            fields = dict(port=public["port"], slot=slot, epoch=epoch)
            if pulse:
                subscribed = client.request("subscribe", intervalMs=5, **fields)
                require(subscribed["result"] == "applied", subscribed)
                response = client.read()
                require(not response["id"], response)
                require(client.request("unsubscribe")["result"] == "applied", "Unsubscribe failed")
            else:
                response = client.request("port", **fields)
            info = response["port"]
            require(response["epoch"] == epoch and info["slot"] == slot and info["deviceSlots"] == 2 and
                    info["lease"] == dict(ready=[point & 0xffffffff, point >> 32], state=state) and
                    "value" not in info and not info["readable"], response)
            receipts.append(dict(epoch=epoch, slot=slot, ready=point, state=state, pulse=pulse))

        for fields, result in ((dict(slot=2), "stale"), (dict(slot=0, row=0), "invalid"),
                               (dict(slot=0, port=ports["meters.offer"]["port"]), "disabled")):
            response = client.request("port", **(dict(port=public["port"], epoch=epoch) | fields))
            require(response["result"] == result and "port" not in response, response)
        check(0, 0, "empty")

        def wait(predicate):
            until = time.monotonic()+4
            while time.monotonic() < until:
                packet = client.request("status")
                if predicate(packet):
                    return packet
            raise AssertionError("No progress at the presentation boundary")

        def through(frame):
            wait(lambda r: r["status"].get("sample", {}).get("frame", -1) >= frame)

        def send(port, payload):
            reply = client.send(epoch, ports[port], payload)
            require(reply["result"] == "queued", reply)
            ticket = reply["receipt"]["ticket"]
            for _ in range(60):
                response = client.receipt(epoch, ticket)
                if response["result"] != "queued":
                    break
            require(response["result"] == "applied", response)
            return response["receipt"]["frame"]

        def change(value):
            if mixed:
                frame = send("meters.set", struct.pack("<II", value, 0))
                info = client.request("port", epoch=epoch, port=ports["meters.bias"]["port"], row=0)["port"]
                require(info["value"]["words"][:2] == [1, value] and "deviceSlots" not in info, info)
                host.append(dict(epoch=epoch, frame=frame, value=value, sequence=info["sequence"]))

        def post(slot, point, index, inspect=True):
            frame = send("meters.offer", struct.pack("<QII", point, slot, index*16))
            issued.append(dict(epoch=epoch, slot=slot, ready=point, offset=16*index, frame=frame))
            if not inspect:
                return frame
            meta = client.request("port", port=public["port"], epoch=epoch)
            require(meta["port"]["count"] == 1 and not meta["port"]["readable"], meta)
            row = client.request("port", port=public["port"], row=0, epoch=epoch)
            require(row["result"] == "disabled" and "port" not in row, row)
            return frame

        def produce(slot, point, value, index, final=False):
            worker = writers[slot]
            command(worker, f"{point} {value} {index} {int(final)}")
            require(int(line(worker, b"READY ")) == point, "Missing producer completion")
            if final:
                require(worker.wait(timeout=8) == 0, "Producer exit failed")

        # No signal yet. The submit thread must not wait for a future producer.
        begin = post(0, 1, 2)
        check(0, 1, "offered", pulse=True)
        change(4)
        through(begin+6)
        produce(0, 1, 17, 2)
        require(int(line(writers[0], b"RETURNED ")) == 1, "First slot not returned")
        check(0, 1, "submitted")
        # Reuse after return and verify an already-ready frame sees it immediately.
        change(6)
        produce(0, 2, 35, 1)
        second = post(0, 2, 1)
        require(int(line(writers[0], b"RETURNED ")) == 2, "Second slot not returned")
        through(second+4)
        check(0, 2, "submitted", pulse=True)
        # Pulse a single physical allocation through different offsets and
        # values. Each later update depends on the preceding GPU return.
        for n in range(burst):
            point, index = 3+n, n%3
            produce(0, point, 35 if n%2 else 15, index)
            post(0, point, index, inspect=False)
            require(int(line(writers[0], b"RETURNED ")) == point, ("Lost return", point))
        if burst:
            check(0, 2+burst, "submitted")
        pending = 3+burst
        # Neither command has caused a physical release. Replace one offer
        # by a different slot and retire the other with its world.
        post(1, 1, 2)
        check(1, 1, "offered")
        post(0, pending, 1)
        check(1, 1, "discarded")
        check(0, pending, "offered")
        prior = epoch
        require(client.request("restart")["result"] == "queued", "Restart refused")
        wait(lambda r: r["epoch"] != epoch)
        epoch, ports = client.ports()
        public = ports["meters.total"]
        stale = client.request("port", port=public["port"], epoch=prior, slot=0)
        require(stale["result"] == "stale" and "port" not in stale, stale)
        check(1, 1, "discarded")
        check(0, pending, "discarded")
        # A late signal for a retired offer must never enter the new world.
        # The producer retires its own queue and destroys its local view.
        produce(0, pending, 61, 1, True)
        check(0, pending, "discarded")
        # The neighboring process signals its version and goes away before
        # the command is even offered. Device memory must still be readable.
        change(3)
        produce(1, 2, 27, 0, True)
        last = post(1, 2, 0)
        through(last+6)
        check(1, 2, "submitted")
        wide = (0xf0020001 << 32) | 0x7654321
        missing = post(0, wide, 1)
        through(missing+6)
        check(0, wide, "offered")
    return issued, receipts, host


def stage(name, path, original, pipe, tail):
    # Initially no device input. One invalid edit must fail before contacting
    # the broker. Then give the host only a fragment of the second allocation.
    evidence = []
    with Client(name, timeout=20) as client:
        def until(predicate):
            end = time.monotonic()+4
            while time.monotonic() < end:
                reply = client.request("status")
                state = reply["status"]
                if "sample" in state and predicate(state):
                    entry = {k: state.get(k, 0) for k in ("reloadRequested", "reloadWaiting",
                                                         "reloadApplied", "reloadFailed")}
                    entry.update(epoch=reply["epoch"], frame=state["sample"]["frame"])
                    evidence.append(entry)
                    return entry
            raise AssertionError(("Stalled during deferred handoff", evidence))

        def load(data):
            path.write_bytes(data)
            r = client.request("reload", epoch=live["epoch"])
            require(r["result"] == "queued", r)

        live = until(lambda s: True)
        bad = json.loads(original)
        bad["compute"]["steps"][0]["ports"][0]["publication"]["format"] = "incorrect"
        load(json.dumps(bad).encode("utf8"))
        refused = until(lambda s: s["reloadFailed"] == 1)
        require(refused["epoch"] == live["epoch"] and not refused["reloadApplied"], refused)
        load(original)
        started = until(lambda s: s.get("reloadWaiting") == 2)
        kept = until(lambda s: s["sample"]["frame"] >= started["frame"]+24)
        require(kept["epoch"] == started["epoch"] == live["epoch"] and
                kept["reloadWaiting"] == 2 and not kept["reloadApplied"], kept)
        # Drop the candidate while awaiting the second slot. Losing the
        # partial handoff here would consume slot 0 twice on the next retry.
        load(original)
        until(lambda s: s.get("reloadWaiting") == 3)
        pipe.write(tail)
        pipe.flush()
        ready = until(lambda s: s["reloadApplied"] == 3)
        require(ready["epoch"] == live["epoch"] and not ready["reloadWaiting"], ready)
    return evidence


def launch(args, folder):
    project = folder/"producer"
    project.mkdir()
    mixed = bool(args.bias)
    for src in ("device.ts", "ports.ts", "paired.ts"):
        shutil.copy2(HERE/src, project/src)
    shutil.copy2(args.module, project/"device.dll")
    if mixed:
        shutil.copy2(args.bias, project/"bias.dll")
        shutil.copy2(args.relay, project/"relay.dll")
    if args.provider == "NONE":
        source = HERE/("VisualMixed.ts" if mixed else "VisualRecords.ts")
    else:
        source = HERE/("mixed.ts" if mixed else "records.ts")
    subprocess.run([args.node, ROOT/"authoring/build.mjs", source, "--out", project/"base.ir.json"],
                   cwd=ROOT, timeout=60, check=True)
    path = project/"base.ir.json"
    original = path.read_bytes()
    if args.late:
        path.write_text(json.dumps(fixed_geometry(json.loads(original), 0)), encoding="utf8")
    name = "records-"+uuid.uuid4().hex
    out = folder/"run"
    subprocess.run([args.node, ROOT/"tools/launcher/launch.mjs", project/("paired.ts" if mixed else "device.ts"), "--bin", args.host.parent,
                    "--set", "--ipc="+name, "--set", "--paused", "--set", "--sequence=layers", "--set",
                    "--no-capture", "--out", out, "--prepare"], cwd=ROOT, timeout=60, check=True)
    env = dict(os.environ, VK_LAYER_VALIDATE_SYNC="1")
    log = folder/"session.log"
    try:
        with ExitStack() as peers:
            writers = [start(peers, [args.writer, "--records"], env=env) for _ in range(2)]
            with ExitStack() as transfers:
                packet, handles = bytearray(), []
                for i, child in enumerate(writers):
                    header = bytes.fromhex(line(child, b"INFO ").decode("ascii"))
                    remote = [int(x) for x in line(child, b"HANDLES ").split()]
                    local = transfers.enter_context(inherited(child, remote))
                    handles.extend(local)
                    packet += struct.pack("<I", i)+header+struct.pack("<3Q", *local)
                startup = subprocess.STARTUPINFO(lpAttributeList={"handle_list": handles})
                screen = peers.enter_context(log.open("wb"))
                proc = peers.enter_context(subprocess.Popen(
                    [args.host, out/"launch.json"], cwd=folder, stdin=subprocess.PIPE, stdout=screen,
                    stderr=subprocess.STDOUT, close_fds=True, startupinfo=startup,
                    env=dict(env, STUDIO_GPU_TRACE="1", STUDIO_SUBMISSION_TRACE="1")))
                peers.callback(lambda: proc.kill() if proc.poll() is None else None)
            split = len(packet)//2+3 if args.late else len(packet)
            proc.stdin.write(packet[:split])
            proc.stdin.flush()
            for child in writers:
                command(child, "inherited")
            if args.late:
                proof = stage(name, path, original, proc.stdin, packet[split:])
                (folder/"staging.json").write_text(json.dumps(proof, indent=2), encoding="utf8")
            offers, receipts, host = interact(name, writers, mixed, args.burst)
            (folder/"host.json").write_text(json.dumps(host, indent=2), encoding="utf8")
            (folder/"leases.json").write_text(json.dumps(receipts, indent=2), encoding="utf8")
            (folder/"offers.json").write_text(json.dumps(offers, indent=2), encoding="utf8")
            require(proc.wait(timeout=35) == 0, "Player failure")
    except BaseException:
        if log.exists():
            print(log.read_text(encoding="utf8", errors="replace")[-1600:])
        raise

def verify(args, folder):
    text = (folder/"session.log").read_text(encoding="utf8")
    if args.provider == "NONE":
        require("physics=inactive" in text and "physics steps=0 " in text, text[-1800:])
    require("Vulkan errors=0 warnings=0" in text and "failed=0" in text, text[-800:])
    offers = json.loads((folder/"offers.json").read_bytes())
    host = json.loads((folder/"host.json").read_bytes())
    require(len(host) == (3 if args.bias else 0), host)

    def trace(label):
        return [dict(item.split("=", 1) for item in row.split()[1:]) for row in text.splitlines()
                if row.startswith(label+" ")]

    if args.late:
        edit, = (line for line in text.splitlines() if line.startswith("reload="))
        require("reload=3 epoch=1 " in edit and " compute=1" in edit, edit)
        rebind, = trace("gpu_compute_rebind")
        require(rebind["inputs"] == "1" and rebind["enabled"] == "1", rebind)
        require(len(trace("world_install")) == 1, "A record source edit reinstalled the world")
    streams = [{k: int(v) for k, v in row.items()} for row in trace("gpu_records")]
    shared, = {r["channel"] for r in streams if r["ready"]}
    frames = [r for r in streams if r["channel"] == shared]
    cpu = [r for r in streams if r["channel"] != shared]
    first = frames[0]["frame"]
    require((first >= 24 if args.late else first == 0), first)
    require(len(cpu) == (240-first if host else 0), ("CPU records", len(cpu)))
    submissions = [row for row in trace("gpu_submit") if row.get("source") == "render"]
    require(len(submissions) == len(frames)+first == text.count("submissions=1 draws=") == 240,
            ("Frame loss", len(submissions), len(frames)))
    geometry = trace("gpu_geometry")
    require(len(geometry) == 240 and all(r["uploads"] == r["readback_bytes"] == r["copied_bytes"] == "0"
                for r in geometry[first:]), "Unexpected transfer")
    ready = {(0, 1): 17, (0, 2): 35, (1, 2): 27}
    ready.update({(0, 3+n): 35 if n%2 else 15 for n in range(args.burst)})
    actual, states = {}, Counter()
    slots = {int(r["slot"]) for r in submissions}
    require(slots == set(range(len(slots))), slots)
    # A live clock can select a peer queue even when no solver owns it.
    # Paused direct physics still contributes its own dependency on that peer.
    if args.provider != "NONE":
        require("physics=direct " in text, "Missing paused solver")
    baseline_wait = int(args.provider != "NONE" and "producer_queue=same_family" in text)
    for r in submissions[:first]:
        require(int(r["signals"]) == 1 and int(r["waits"]) == baseline_wait, r)
    values, pages = [0]*first, {}
    for i, (row, call) in enumerate(zip(frames, submissions[first:], strict=True), first):
        state = row["state"]
        states[state] += 1
        require(row["frame"] == i and row["upload"] == 0 and row["reserved"] == (20 if host else 4)*len(slots), row)
        bias = 0
        if host:
            local = cpu[i-first]
            changes = [p for p in host if p["epoch"] == row["generation"] and p["frame"] <= i]
            bias = changes[-1]["value"] if changes else 0
            require(all(local[k] == row[k] for k in ("frame", "world", "generation", "reserved")) and
                    local["sequence"] == len(changes) and local["count"] == bool(changes) and
                    local["state"] == local["ready"] == local["offset"] == 0, local)
            if changes:
                require(changes[-1]["sequence"] == len(changes), changes)
            version = local["world"], local["generation"], local["sequence"]
            before = pages.get(call["slot"], (0, 0, 0))
            upload = 0 if before == version else 16 if changes else 4 if before[2] else 0
            require(local["upload"] == upload, (local, before, upload))
            pages[call["slot"]] = version
        expected = [p for p in offers if p["epoch"] == row["generation"] and p["frame"] <= i]
        require(row["sequence"] == len(expected), (i, row, offers))
        if expected:
            require(all(row[k] == expected[-1][k] for k in ("ready", "slot", "offset")), row)
        if state == 3:
            key = (row["slot"], row["ready"])
            require(key in ready and key not in actual, row)
            actual[key] = i
            require(not host or bias > 0, ("Mixed reader did not receive both inputs", i))
        values.append(bias+(ready[key] if state == 3 else 0))
        require(int(call["signals"]) == 1+(state == 3) and int(call["waits"]) == baseline_wait+(state == 3), (i, call))
    require(set(actual) == set(ready) and actual[0, 1] >= offers[0]["frame"]+6 and
            actual[0, 2] == offers[1]["frame"] and actual[1, 2] == offers[-2]["frame"], (actual, offers))
    for n in range(args.burst):
        require(actual[0, 3+n] == offers[2+n]["frame"], ("Deferred ready burst", n))
    require(states[1] >= 12 and states[2] >= 6 and frames[-1]["state"] == 1, states)
    # Build independent deterministic CPU vertices for both eye images.
    require(set(values) == ({0, 4, 6, 3, 21, 41, 30} if host else {0, 17, 35, 27}), set(values))
    baseline = {v: reference(args.host.with_name("studio.exe"), folder, v) for v in sorted(set(values))}
    require(len({x for pair in baseline.values() for x in pair}) == 2*len(baseline), "Ineffective reference")
    layers = folder/"run/layers"
    require(len(list(layers.glob("*.png"))) == 480, "Missing output layers")
    for i, value in enumerate(values):
        require(eyes(layers, i) == baseline[value], (i, value))
    proof = dict(host=digest(args.host), writer=digest(args.writer), module=digest(args.module),
                 program=digest(folder/"producer/base.ir.json"), frames={str(k): v for k, v in actual.items()},
                 log=digest(folder/"session.log"), offers=offers, leases=json.loads((folder/"leases.json").read_bytes()),
                 states=states, layers=480, baseline=baseline, host_changes=host,
                 host_bytes=sum(r["upload"] for r in cpu), shared_bytes=sum(r["upload"] for r in frames))
    if args.late:
        staging = json.loads((folder/"staging.json").read_bytes())
        require(staging[-1]["frame"] >= first > staging[-2]["frame"], (first, staging))
        proof.update(staging=staging, first_binding=first)
    if host:
        proof.update(bias=digest(args.bias), relay=digest(args.relay))
    (folder/"device.json").write_text(json.dumps(proof, indent=2), encoding="utf8")
    print("Verified 480 layers, two processes,", len(actual), "leases, states", states)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for name in ("host", "writer", "module"):
        parser.add_argument("--"+name, type=lambda x: Path(x).resolve(strict=True), required=True)
    for name in ("bias", "relay"):
        parser.add_argument("--"+name, type=lambda x: Path(x).resolve(strict=True))
    parser.add_argument("--out", type=Path)
    parser.add_argument("--node", default="node")
    parser.add_argument("--provider", choices=["MODULE", "BUILTIN", "NONE"], default="MODULE")
    parser.add_argument("--late", action="store_true")
    parser.add_argument("--burst", type=int, default=0)
    args = parser.parse_args()
    if bool(args.bias) != bool(args.relay):
        parser.error("Mixed readers require both --relay and --bias")
    if args.burst and (not args.bias or not 0 <= args.burst <= 32):
        parser.error("Use --burst 1..32 with mixed readers")
    if args.out:
        args.out.mkdir(parents=True)
        launch(args, args.out.resolve())
        verify(args, args.out.resolve())
    else:
        with tempfile.TemporaryDirectory() as temp:
            launch(args, Path(temp))
            verify(args, Path(temp))
