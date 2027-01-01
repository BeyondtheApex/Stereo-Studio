"""Verify per-output project triggers with the production launch path and real EXR files."""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import threading
import uuid
import sys
import tempfile

from check import HERE, ROOT, invoke, require

sys.path.insert(0, str(ROOT / "tests/gpu"))
from check_planes import scanlines
from check_scheduled import emitted

sys.path.insert(0, str(ROOT / "tools"))
from control import Client


MODES = ("instant", "frozen", "split", "integrate", "fast", "fast-exact")


def verify(folder, mode, log, decode):
    require("Vulkan errors=0 warnings=0" in log, log[-1200:])
    with (folder/"frames.csv").open(encoding="utf-8", newline="") as stream:
        steps = list(csv.DictReader(stream))
    display = [s for s in steps if int(s["presented"])]
    require(len(display) == 13 and [int(x["tick"]) for x in display] == [i*120//90 for i in range(13)],
            "An offscreen request advanced the visible timeline")
    require(all(int(x["frame"]) == i and int(x["version"]) == (1 << 40)+i
                for i, x in enumerate(steps)), "Missing or duplicate publication")
    indexed = [i/90 for i in (1, 6, 11)]
    meter = ([i/180 for i in range(25)] if mode == "fast-exact" else
             [i/24 for i in range(4)] if mode == "split" else
             [i/90 for i in range(13)] if mode == "fast" else [i/15 for i in range(3)])
    requests = 2*len(indexed)+len(meter)
    clock, = emitted(log, "camera_clock")
    require(clock["requests"] == requests and clock["skipped"] == (12 if mode == "fast" else 0), clock)
    require(sum(int(s["photo"]) for s in steps) == len(set(indexed+meter)), clock)
    stats = emitted(log, "photos")
    require(len(stats) == 3, stats)
    entries = []
    for slot, expected in enumerate((indexed, indexed, meter)):
        manifest, = (folder/"shots"/f"output-{slot}").rglob("manifest.jsonl")
        track = [json.loads(line) for line in manifest.read_bytes().splitlines()]
        pictures = []
        for entry in track:
            index = len(pictures)
            seconds = expected[index]
            frame = steps[entry["frame"]]
            if entry["status"] != "written":
                # Only the overloaded meter uses a droppable readback every
                # display. Deadline collapse and writer backpressure are disjoint.
                count = entry.get("count", 1)
                require(mode == "fast" and slot == 2 and entry["index"] == entry["frame"] == index
                        and entry["version"] == int(frame["version"])
                        and entry["timing"]["physicsTick"] == int(frame["tick"])
                        and abs(entry["timeSeconds"]-seconds) < 1.e-9, entry)
                if entry["status"] == "gaps":
                    require(index+count-1 == entry["lastFrame"] and count == entry["dropped"] > 1
                            and entry["invalid"] == 0, entry)
                else:
                    require(entry["status"] == "dropped" and count == 1, entry)
                pictures.extend([None]*count)
                continue
            require(entry["index"] == index and entry["depthMeters"]
                    and entry["files"] == ["linear.exr"] and (entry["width"], entry["height"], entry["layers"]) == (320, 180, 1)
                    and int(frame["photo"]) and abs(float(frame["time_s"])-seconds) < 1.e-6
                    and abs(entry["timeSeconds"]-seconds) < 1.e-9
                    and abs(entry["timing"]["sampleSeconds"]-seconds) < 1.e-9
                    and entry["version"] == int(frame["version"])
                    and entry["timing"]["physicsTick"] == int(frame["tick"]), entry)
            require(("shutter" in entry) == (mode == "integrate"), entry)
            if "shutter" in entry:
                taps = entry["shutter"]["taps"]
                require(abs(sum(t["weight"] for t in taps)-1) < 1.e-6 and
                        all(int(steps[t["frame"]]["version"]) == t["version"] and
                            int(steps[t["frame"]]["tick"]) == t["tick"] for t in taps), taps)
            image = manifest.parent/entry["path"]/"linear.exr"
            color, depth = scanlines(image, 320, 180, 1, True, decode)
            pictures.append(dict(seconds=seconds, frame=entry["frame"], tick=int(frame["tick"]),
                                 rgb=hashlib.sha256(color[0]).hexdigest(),
                                 depth=hashlib.sha256(depth[0]).hexdigest()))
        cost = stats[slot]
        lost = pictures.count(None)
        require(cost["submitted"] == len(pictures) == len(expected) and
                cost["written"] == len(pictures)-lost > 0 and cost["dropped"] == lost and
                cost["skipped"] == (12 if mode == "fast" and slot == 2 else 0) and
                not any(cost[k] for k in ("failed", "invalid", "nonfinite")), cost)
        entries.append(pictures)
    require(entries[0] == entries[1], "One named source produced two versions or two images")
    if mode not in ("split", "fast"):
        first = entries[0][1]
        other = next(e for e in entries[2] if e["seconds"] == first["seconds"])
        require(first["frame"] == other["frame"] and first["rgb"] != other["rgb"],
                "Coincident triggers must share a snapshot and preserve their own views")
    if mode == "frozen":
        queue, = emitted(log, "frozen_camera")
        require(queue["drawn"] == queue["captured"] == 6 and queue["joined"] == 3 and
                queue["deliveries"] == 9 and not any(queue[k] for k in
                ("pending", "rejected", "cancelled", "held_bytes", "undelivered")), queue)
    return entries


def reject(host, folder, stage):
    launch = folder/"launch.json"
    data = json.loads(launch.read_bytes())
    meter, flash = data["events"]["sources"]
    source = folder/"bad.json"
    for reason, sources in (
            ("Unbound scene output event", None),
            ("Missing scene event", [meter]),
            ("Unknown or duplicate scene event", [meter, meter]),
            ("Unknown or duplicate scene event", [meter, flash | {"name": "capture"}]),
            ("Unordered", [meter, flash | {"frames": [1, 1]}]),
            ("duration", [meter, flash | {"frames": [13]}]),
            ("single source", [meter, flash | {"frequencyHz": 1}])):
        altered = data.copy()
        if sources is None:
            del altered["events"]
        else:
            altered["events"] = dict(sources=sources)
        source.write_text(json.dumps(altered), encoding="utf-8")
        invoke(host, "--check", source, cwd=stage, code=1, reason=reason)
    require(not (folder/"shots").exists() and json.loads(launch.read_bytes()) == data,
            "Invalid trigger created a take or changed the accepted request")


def replacement(host, folder, frames=3600):
    """Reject an unknown source on a live scene, then reroute at a single commit."""
    stage = folder/"watch"
    stage.mkdir()
    initial = folder/"instant"
    ir = stage/"program.ir.json"
    shutil.copyfile(initial/"program.ir.json", ir)
    plan = json.loads((initial/"launch.json").read_bytes())
    channel = "cameras-"+uuid.uuid4().hex
    plan["options"].update({"--watch": {"project": True}, "--frames": {"project": str(frames)},
                            "--ipc": {"project": channel}})
    # Allow two publisher polling periods even on a warmed, fast GPU.
    late = frames-148
    plan["events"]["sources"] = [dict(name="flash", frames=[2, late]),
                                   dict(name="meter", frames=[3, late+1])]
    launch = stage/"launch.json"
    launch.write_text(json.dumps(plan), encoding="utf-8")
    invoke(host, "--check", launch, cwd=stage)
    original = ir.read_bytes()

    def switch(left, right):
        program = json.loads(original)
        cameras = program["outputs"]["pipelines"][1:]
        for pipeline, source in zip(cameras, (left, right), strict=True):
            pipeline["schedule"]["event"] = source
        temp = ir.with_suffix(".writing")
        temp.write_text(json.dumps(program), encoding="utf-8")
        temp.replace(ir)

    failed = installed = 0
    run = stage/"run.log"
    with run.open("w", encoding="utf-8") as log, subprocess.Popen(
            [host, launch], cwd=stage, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, encoding="utf8", errors="replace") as child:
        guard = threading.Timer(90, child.kill)
        guard.start()
        try:
            for line in child.stdout:
                log.write(line)
                if line.startswith("start extent="):
                    # All streams have their own event. A disconnected
                    # generic shutter must not accept and lose an IPC edge.
                    with Client(channel, timeout=10) as client:
                        status = client.request("status")
                        require(status["result"] == "snapshot" and not status["status"]["captureEnabled"], status)
                        for op in ("capture", "record", "stopRecording"):
                            reply = client.request(op)
                            require(reply["result"] == "disabled", reply)
                    switch("unknown", "meter")
                if line.startswith("Kept previous program."):
                    require(not failed and not installed and "Unknown or duplicate scene event flash" in line, line)
                    failed += 1
                    switch("meter", "flash")
                if line.startswith("reload="):
                    require(failed and not installed, line)
                    installed = int(line.split("frame=", 1)[1].split()[0])
            require(child.wait() == 0, "Scene watch failed")
        except BaseException:
            if child.poll() is None:
                child.kill()
            raise
        finally:
            guard.cancel()
    require(failed == 1 and 3 < installed < late and "Vulkan errors=0 warnings=0" in run.read_text(encoding="utf8"),
            (failed, installed))
    for stream, expected in enumerate(([2, late+1], [2, late+1], [3, late])):
        manifest, = (stage/"shots"/f"output-{stream}").rglob("manifest.jsonl")
        rows = [json.loads(line) for line in manifest.read_bytes().splitlines()]
        require([r["frame"] for r in rows] == expected and all(r["status"] == "written" for r in rows), rows)
    print("PASS 3 manual commands disabled, rejected unbound scene, swapped at frame", installed, "and delivered 6 ordered outputs")


def exercise(folder, args):
    project = folder/"project.ts"
    shutil.copyfile(HERE/"shutter.ts", project)
    shutil.copyfile(HERE/"lenses.ts", folder/"lenses.ts")
    records = {}
    for mode in MODES:
        stage = folder/mode
        asset = folder/(mode+".txt")
        asset.write_text(mode, encoding="utf-8")
        invoke(args.node, ROOT/"tools/launcher/launch.mjs", project, "--asset", "mode="+str(asset),
               "--out", stage, "--bin", args.host.parent, "--prepare", cwd=folder)
        if mode == "instant":
            reject(args.host, stage, folder)
        log = invoke(args.host, stage/"launch.json", cwd=folder)
        (stage/"run.log").write_text(log, encoding="utf-8")
        records[mode] = verify(stage, mode, log, args.decode)
        print(mode, [len(entries) for entries in records[mode]], "dropped",
              sum(entries.count(None) for entries in records[mode]), flush=True)
    require(records["instant"] == records["frozen"], "Taking a frozen snapshot changed its image")
    for instant, integrated in zip(records["instant"], records["integrate"], strict=True):
        require([p["depth"] for p in instant] == [p["depth"] for p in integrated],
                "Integrated depth came from a non-anchor sample")
    replacement(args.host, folder)
    (folder/"verified.json").write_text(json.dumps(records, indent=2), encoding="utf-8")
    print("PASS 6 typed projects, 78 visible frames, 7 rejected triggers, 87 capture receipts")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", required=True, type=Path)
    parser.add_argument("--node", required=True)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--decode", action="store_true")
    options = parser.parse_args()
    options.host = options.host.resolve(strict=True)
    if options.out:
        options.out.mkdir(parents=True, exist_ok=False)
        exercise(options.out.resolve(), options)
    else:
        with tempfile.TemporaryDirectory(prefix="studio-scene-signals-") as path:
            exercise(Path(path), options)
