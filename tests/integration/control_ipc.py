"""Run the real scheduler with a separate local client, including a stopped reader."""
import argparse
import csv
import json
import math
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time
import uuid

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/entities"))
from behavior_playback import call, require
sys.path.insert(0, str(ROOT / "tools"))
from control import Client


def run(player, scene, path, frames, interact, *options, environment=None, missing_contacts=0):
    path.mkdir()
    channel = "integration-" + uuid.uuid4().hex
    args = [player, "--headless", "--program", scene, "--preset", "live", "--time", "0",
            "--frames", str(frames), "--size", "320x180", "--shadow", "256", "--workers", "2",
            "--ipc", channel, "--validate", "--metrics", path / "frames.csv",
            "--views", path / "views.csv", "--interpolate-physics", "--profile", *options]
    with (path / "player.log").open("w") as out, (path / "errors.log").open("w") as err:
        with subprocess.Popen(args, cwd=ROOT, stdout=out, stderr=err, env=environment) as proc:
            try:
                interact(channel, proc)
                rc = proc.wait(timeout=30)
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait(timeout=10)
    log = (path / "player.log").read_text(encoding="utf8", errors="replace")
    log += (path / "errors.log").read_text(encoding="utf8", errors="replace")
    if missing_contacts:
        require(re.search(rf"^physics steps=.* missing={missing_contacts} .* errors=0 warnings=0 ", log, re.M), log)
    require(rc == (2 if missing_contacts else 0) and f"rendered={frames} presented={frames}" in log and
            "Vulkan errors=0 warnings=0" in log and "dropped_events=0" in log, log)
    def table(name):
        with (path / name).open(encoding="utf8") as f:
            rows = list(csv.DictReader(f))
        require(len(rows) == frames and [int(r["frame"]) for r in rows] == list(range(frames)),
                "Player stopped while serving IPC")
        return rows
    return table("frames.csv"), table("views.csv"), log


def check(player, node, output, scene, visual=False):
    if not scene:
        scene = output / "control.ir.json"
        source = "VisualStartup.ts" if visual else "startup.ts"
        call(node, "authoring/build.mjs", "--out", scene, "tests/runtime/"+source)
    recorded = []
    def expect(reply, kind):
        require(reply["result"] == kind, (kind, reply))
        recorded.append(reply)
        return reply

    def status(client):
        return expect(client.request("status"), "snapshot")

    def until(client, predicate, limit=100):
        for _ in range(limit):
            item = status(client)
            if predicate(item["status"]):
                return item
        raise AssertionError(("No expected telemetry", item))

    samples = []
    def interact(channel, proc):
        with Client(channel, timeout=10) as c:
            item = until(c, lambda s: "gpu" in s and s["sample"]["tick"] > 0)
            epoch = item["epoch"]
            require(item["status"]["captureEnabled"] and item["status"]["realtime"], item)
            # One message split across writes, then invalid and duplicate keys.
            split = c.message("pause", epoch=epoch)
            c.write(split[:6])
            c.write(split[6:] + split + b'{"version":1,"id":3,"op":"pause","op":"play"}\n')
            expect(c.read(), "applied")
            expect(c.read(), "duplicate")
            expect(c.read(), "invalid")
            c.write(b'{"version":2,"id":1,"op":"play"}\n' + b" " * 1025 + b"\n")
            expect(c.read(), "invalid")
            expect(c.read(), "invalid")
            expect(c.request("view", view="pair"), "applied")
            expect(c.request("style", style="ink"), "applied")
            paused = status(c)
            require(paused["status"]["view"] == "pair" and paused["status"]["style"] == "ink" and
                    paused["status"]["paused"], paused)
            samples.append(paused["status"]["sample"]["frame"])
            expect(c.request("play", sampleUs=1, ttlMs=2), "expired")
            expect(c.request("claim", epoch=epoch, ttlMs=1500), "applied")
            stamp = status(c)["clockUs"]
            values = dict(pitchRadians=.1, zoom=1, exposureEv=0)
            burst = [c.message("camera", epoch=epoch, sampleUs=stamp-7+i, ttlMs=1200,
                               camera=dict(values, yawRadians=i / 10)) for i in range(8)]
            c.write(b"".join(burst))
            for _ in burst:
                expect(c.read(), "applied")
            chosen = status(c)["status"]
            require(chosen["cameraSampleUs"] == stamp and chosen["cameraOwned"], chosen)
            samples.append(chosen["sample"]["frame"])
            expect(c.request("camera", epoch=epoch, sampleUs=stamp-1, ttlMs=500,
                             camera=dict(values, yawRadians=.9)), "stale")
            # Leave the lease active and close. The previous native value must
            # be used by both eyes on the next connection without a release.
        with Client(channel) as c:
            native = status(c)["status"]
            require(not native["cameraOwned"] and native["paused"], native)
            reset = status(c)["status"]["sample"]
            samples.append(reset["frame"])
            require(paused["status"]["sample"]["sampleSeconds"] == reset["sampleSeconds"],
                    "Paused clock advanced during control handoff")
            expect(c.request("claim", epoch=epoch, ttlMs=30), "applied")
            until(c, lambda s: not s["cameraOwned"])
            expect(c.request("play"), "applied")
            expect(c.request("subscribe", intervalMs=12), "applied")
            stream = [expect(c.read(), "snapshot") for i in range(5)]
            require(all(r["id"] == 0 for r in stream) and
                    all(a["clockUs"] < b["clockUs"] for a, b in zip(stream, stream[1:])), stream)
            expect(c.request("unsubscribe"), "applied")
            prior = until(c, lambda s: "captures" in s)["status"]["captures"]
            expect(c.request("capture"), "queued")
            until(c, lambda s: s.get("captures", {}).get("written", 0) > prior["written"])
            expect(c.request("record"), "applied")
            until(c, lambda s: s["recording"] and s.get("captures", {}).get("requested", 0) >= prior["requested"]+3)
            expect(c.request("stopRecording"), "applied")
            expect(c.request("restart", epoch=epoch), "queued")
            updated = status(c)
            require(updated["epoch"] == epoch+1 and not updated["status"]["recording"], updated)
            expect(c.request("pause", epoch=epoch), "stale")
            expect(c.request("reload", epoch=epoch+1), "queued")
            updated = until(c, lambda s: s["reloadApplied"] > 0)
            require(not updated["status"]["reloadFailed"] and not updated["status"]["paused"], updated)
            expect(c.request("pause", epoch=epoch), "stale")

    main = output / "main"
    frames, views, log = run(player, scene, main, 300, interact, "--capture", main / "photos",
                             "--photo-every", "10000")
    require("key_presses=1" in log and re.search(r"photos submitted=\d+ written=[1-9]", log), log)
    if visual:
        require("physics=inactive" in log and "physics steps=0 " in log, log)
    before, owned, restored = [views[i] for i in samples]
    for side in ("left", "right"):
        def distance(a, b):
            return math.dist([float(a[f"{side}_eye_{axis}"]) for axis in "xyz"],
                             [float(b[f"{side}_eye_{axis}"]) for axis in "xyz"])
        require(distance(before, owned) > .01 and distance(before, restored) < .0001,
                ("Camera lease failed", side, samples))

    count = 140
    def stall(channel, proc):
        def flood(c):
            data = b"".join(c.message("status") for i in range(65))
            require(len(data) < 4096, "Unbounded test write")
            c.write(data)
        with Client(channel, timeout=10) as c:
            initial = until(c, lambda s: "sample" in s)["status"]["sample"]["frame"]
            expect(c.request("capture"), "disabled")
            flood(c)
            time.sleep(.40)  # Let the byte pipe fill without reading the 65 replies.
        with Client(channel) as c:
            second = status(c)["status"]["sample"]["frame"]
            require(second >= initial+5, ("Slow peer stopped rendering", initial, second))
            flood(c)
            # Exit with an outstanding write. No reader, no FlushFileBuffers.
            proc.wait(timeout=6)
    run(player, scene, output / "stalled", count, stall, "--no-capture")

    for reply in recorded:
        state = reply.get("status", {})
        if "sample" not in state:
            continue
        sample = state["sample"]
        require(sample["frame"] == sample["presentation"] and sample["presented"], sample)
        if "gpu" in state:
            require(0 <= state["gpu"]["frame"] <= sample["frame"] and state["gpu"]["totalMs"] >= 0, state)
    for reply in recorded:
        state = reply.get("status", {})
        if "sample" not in state or not state["captureEnabled"]:
            continue
        index = state["sample"]["frame"]
        require(int(views[index]["epoch"]) == reply["epoch"] and
                int(frames[index]["tick"]) == state["sample"]["tick"] and
                abs(float(views[index]["time_s"])-state["sample"]["sampleSeconds"]) < 1e-5, reply)
        if "gpu" in state:
            gpu = state["gpu"]
            row = frames[gpu["frame"]]
            require(int(views[gpu["frame"]]["epoch"]) == reply["epoch"] and
                    abs(float(row["gpu_ms"])-gpu["totalMs"]) < .0002, ("Stale GPU sample", gpu))

    messages = output / "replies.json"
    messages.write_text(json.dumps(recorded), encoding="utf8")
    call(node, "-e", """
        const {checkRuntimeReply:check}=require('./authoring/generated/checks.cjs')
        const packets=JSON.parse(require('fs').readFileSync(process.argv[1],'utf8'))
        for(const packet of packets)if(!check(packet))throw Error(JSON.stringify(check.errors))
    """, messages)
    print(f"IPC validated {len(recorded)} replies across {len(frames)+count} frames. "
          f"Stereo camera frames {samples}. Saturated reader, late replies, reload and shutdown passed.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--player", required=True, type=Path)
    parser.add_argument("--node", default="node")
    parser.add_argument("--provider", choices=("MODULE", "BUILTIN", "NONE"), default="MODULE")
    parser.add_argument("--program", type=Path)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    if args.out:
        args.out.mkdir(parents=True, exist_ok=False)
        check(args.player.resolve(), args.node, args.out.resolve(), args.program, args.provider == "NONE")
    else:
        with tempfile.TemporaryDirectory(prefix="studio-ipc-") as tmp:
            check(args.player.resolve(), args.node, Path(tmp), args.program, args.provider == "NONE")
