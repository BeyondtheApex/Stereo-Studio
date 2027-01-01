"""A TS project boots two unrelated modules and serves a real control pipe."""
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
import time
import uuid

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path[:0] = [str(ROOT/"tools"), str(ROOT/"tests/entities")]
from behavior_playback import require
from control import Client


def commands(channel, proof):
    def check(reply, kind="snapshot"):
        require(reply["result"] == kind, (reply, kind))
        proof.append(reply)
        return reply

    def until(client, predicate):
        limit = time.monotonic() + 4
        while time.monotonic() < limit:
            sample = check(client.request("status"))
            if predicate(sample):
                return sample
        raise AssertionError("Missed module telemetry")

    with Client(channel, timeout=12) as client:
        status = until(client, lambda r: r["status"].get("sample"))
        first = status["status"]["sample"]["frame"]
        epoch, ports = client.ports()
        require(set(ports) == {"meters.set", "meters.level", "meters.changed", "meters.total"}, ports)
        command, state, event, totals = [ports["meters."+n] for n in ("set", "level", "changed", "total")]
        require(command["writable"] and not command["readable"] and command["stride"] == 8 and
                state["kind"] == "component" and not state["count"] and event["readable"] and
                not totals["writable"] and totals["format"] == "totals.u32x4", ports)

        def data(port, row=0):
            return check(client.request("port", port=port["port"], row=row, epoch=epoch))["port"]

        def send(value, remove=0, target=None, expect="applied"):
            accepted = check(client.send(epoch, command, struct.pack("<II", value, remove),
                                         entity=target), "queued")
            ticket = accepted["receipt"]["ticket"]
            require("tick" not in accepted["receipt"], accepted)
            for _ in range(60):
                answer = client.receipt(epoch, ticket)
                if answer["result"] != "queued":
                    break
            receipt = check(answer, expect)["receipt"]
            require(receipt["ticket"] == ticket and receipt["port"] == command["port"], receipt)
            if expect == "applied":
                require(receipt["frame"] >= first and "tick" in receipt and receipt["sequence"], receipt)
            return receipt

        initial = send(17)
        entity = data(state)["value"]["entity"]
        require(data(totals)["value"]["words"][:4] == [1, 17, 1, 1], "Missing first action")
        change = send(35, target=entity)
        notice = data(event)
        require(notice["correlation"] == change["ticket"] and notice["value"]["entity"] == entity and
                notice["value"]["words"][0] == 35 and data(state)["value"]["words"][0] == 35 and
                data(totals)["value"]["words"][:4] == [1, 35, 2, 2], (change, notice))
        send(0, 1, entity)
        require(data(totals)["value"]["words"][:4] == [0, 0, 3, 3], "Stale component after remove")
        send(99, target=[entity[0], entity[1] ^ 1], expect="stale")
        require(data(totals)["sequence"] == 3, "Stale request published")
        check(client.request("port", port=state["port"], row=0, epoch=epoch), "stale")
        check(client.request("port", port=command["port"], row=0, epoch=epoch), "disabled")
        check(client.request("port", port=state["port"], epoch=epoch+1), "stale")
        check(client.request("send", port=totals["port"], ttlMs=500, epoch=epoch,
                             value={"words": [0]*client.width}), "disabled")
        check(client.request("send", port=command["port"], ttlMs=500, epoch=epoch,
                             value={"words": [1]*client.width}), "invalid")

        # A stream pulse must never replay an old event to either subscriber.
        check(client.request("subscribe", epoch=epoch, intervalMs=5,
                             port=totals["port"], row=0), "applied")
        for _ in range(3):
            pulse = check(client.read())
            require(pulse["id"] == 0 and pulse["port"]["sequence"] == 3 and
                    pulse["port"]["value"]["words"][:4] == [0, 0, 3, 3], pulse)
        check(client.request("unsubscribe"), "applied")
        status = check(client.request("status"))
        bus = status["status"]["bus"]
        require(bus["systems"] == 2 and bus["ports"] == 4 and bus["events"] == bus["commands"] ==
                bus["mutations"] == bus["publications"] == bus["delivered"] == 3 and
                bus["refused"] == 1 and not bus["pending"] and not bus["dropped"], bus)
        check(client.request("subscribe", epoch=epoch, intervalMs=5,
                             port=totals["port"], row=0), "applied")
        check(client.request("restart"), "queued")
        # An old numeric slot cannot silently follow the replacement world.
        for _ in range(30):
            pulse = client.read()
            require(pulse["id"] == 0, pulse)
            if pulse["epoch"] != epoch:
                check(pulse, "stale")
                require("port" not in pulse, pulse)
                break
            check(pulse)
        else:
            raise AssertionError("Missing terminal pulse")
        until(client, lambda r: r["epoch"] != epoch)
        check(client.receipt(epoch, initial["ticket"]), "stale")
        check(client.send(epoch, command, struct.pack("<II", 55, 0)), "stale")
        epoch, again = client.ports()
        require(not again["meters.total"]["count"] and not again["meters.level"]["count"], again)
        command = again["meters.set"]
        send(27)
        require(data(again["meters.total"])["value"]["words"][:4] == [1, 27, 1, 1], again)
        last = check(client.request("status"))["status"]["sample"]
        print("ports", len(ports), "first", first, "post_reset", last["frame"], "bus", bus)


def run(args, root):
    args.host = args.host.resolve(strict=True)
    project = root/"producer"
    project.mkdir()
    shutil.copyfile(HERE/"ports.ts", project/"project.ts")
    for name in ("relay", "aggregate"):
        shutil.copyfile(getattr(args, name), project/(name+".dll"))
    if args.provider == "NONE":
        source = "tests/native/VisualRecords.ts" if args.records else "tests/runtime/VisualStartup.ts"
    else:
        source = "tests/native/records.ts" if args.records else "tests/runtime/startup.ts"
    flags = ["--set", "--paused", "--set", "--sequence=layers", "--set", "--no-capture"] if args.records else []
    subprocess.run([args.node, ROOT/"authoring/build.mjs", source,
                    "--out", project/"base.ir.json"], cwd=ROOT, timeout=60, check=True)
    name = "channels-"+uuid.uuid4().hex
    out = root/"run"
    subprocess.run([args.node, ROOT/"tools/launcher/launch.mjs", project/"project.ts",
                    "--bin", args.host.parent, "--set", "--ipc="+name, *flags, "--out", out, "--prepare"],
                   cwd=ROOT, timeout=60, check=True)
    proof = []
    log = root/"session.log"
    env = dict(os.environ)
    if args.records:
        env.update(STUDIO_GPU_TRACE="1", VK_LAYER_VALIDATE_SYNC="1")
    try:
        with log.open("w") as f, subprocess.Popen([args.host, out/"launch.json"], stdout=f,
                                                 stderr=subprocess.STDOUT, cwd=root, env=env) as proc:
            try:
                commands(name, proof)
                require(proc.wait(timeout=30) == 0, proc.returncode)
            finally:
                if proc.poll() is None:
                    proc.kill()
    except BaseException:
        print(log.read_text(encoding="utf8", errors="replace")[-2400:])
        raise
    text = log.read_text(encoding="utf8", errors="replace")
    if args.provider == "NONE":
        require("physics=inactive" in text and "physics steps=0 " in text, text[-1800:])
    require("Vulkan errors=0 warnings=0" in text and "failed=0" in text and "publications=4" in text and
            "rendered=240 presented=240" in text, text[-2000:])
    with (out/"frames.csv").open() as f:
        rows = list(csv.DictReader(f))
    require(len(rows) == 240 and all(int(r["frame"]) == i for i, r in enumerate(rows)), "Frame loss")
    (root/"proof.json").write_text(json.dumps(proof), encoding="utf8")
    subprocess.run([args.node, "-e", """
        const {checkRuntimeReply: check}=require('./authoring/generated/checks.cjs');
        for(const packet of JSON.parse(require('fs').readFileSync(process.argv[1],'utf8')))
            if(!check(packet))throw Error(JSON.stringify(check.errors));
    """, root/"proof.json"], cwd=ROOT, check=True, timeout=15)
    print("checked", len(proof), "replies, frames", len(rows))
    if args.records:
        from records import verify
        verify(args.host.with_name("studio.exe"), root)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for k in ("host", "relay", "aggregate"):
        parser.add_argument("--"+k, type=Path, required=True)
    parser.add_argument("--node", default="node")
    parser.add_argument("--provider", choices=["MODULE", "BUILTIN", "NONE"], default="MODULE")
    parser.add_argument("--records", action="store_true")
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    if args.out:
        args.out.mkdir(parents=True)
        run(args, args.out.resolve())
    else:
        with tempfile.TemporaryDirectory() as temp:
            run(args, Path(temp))
