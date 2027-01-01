"""File and timing oracle for a multi-camera recording and a relocated offline replay."""
import csv
import json
import sys

from ports import ROOT, require
from records import digest

sys.path.insert(0, str(ROOT/"tests/gpu"))
from check_planes import scanlines
from check_scheduled import emitted


def sampling(take, frames):
    """Reconstruct release indices only from admitted commands, named inputs and source time."""
    shutter = take["context"]["shutter"]
    require(shutter["files"] and shutter["photoEvery"] == 10000 and
            not shutter["photoWarmup"] and not shutter["photoHz"], shutter)
    sources = {item["name"]: item for item in shutter["events"]["sources"]}
    flash = sources["flash"]["frames"]
    hz = sources["meter"]["frequencyHz"]
    meter, manual = [], [0]  # Default channel uses photoEvery=10000.
    epoch = deadline = offset = 0
    for row, sample in zip(frames, take["frames"], strict=True):
        at = float(row["time_s"])
        if sample["generation"] != epoch:
            epoch, deadline = sample["generation"], 0
        if at+1.e-6 >= deadline/hz:
            meter.append(sample["frame"])
            deadline += 1
        end = offset + sample["requests"]
        for request in take["requests"][offset:end]:
            if request["command"]["op"] == "capture" and request["result"] == "queued":
                manual.append(sample["frame"])
        offset = end
    require(len(manual) == 2 and manual[1] and len(meter) > 30 and epoch == 2,
            ("Missing manual, periodic or reset observation", manual, len(meter), epoch))
    return flash, flash, meter, manual


def read(folder, take, decode):
    with (folder/"frames.csv").open(encoding="utf8", newline="") as f:
        frames = list(csv.DictReader(f))
    log = (folder/"session.log").read_text(encoding="utf8")
    slots = sampling(take, frames)
    due = set().union(*slots)
    require([int(row["frame"]) for row in frames if int(row["photo"])] == sorted(due),
            "Display requested an unbound camera or failed to request a due camera")
    clock, = emitted(log, "camera_clock")
    require(clock["key_presses"] == 1 and clock["requests"] == sum(map(len, slots))
            and not clock["skipped"], clock)
    queue, = emitted(log, "frozen_camera")
    require(queue["drawn"] == queue["captured"] == queue["joined"] == len(slots[0])
            and queue["deliveries"] == 2*len(slots[0])
            and all(queue[k] == 0 for k in ("pending", "rejected", "cancelled", "held_bytes", "undelivered")),
            queue)
    photos = emitted(log, "photos")
    require(len(photos) == len(slots), photos)
    tracks = []
    for slot, (expected, summary) in enumerate(zip(slots, photos, strict=True)):
        require(summary["submitted"] == summary["written"] == len(expected)
                and not any(summary[k] for k in ("invalid", "nonfinite", "dropped", "failed")), summary)
        manifest, = (folder/"shots"/f"output-{slot}").rglob("manifest.jsonl")
        entries = [json.loads(line) for line in manifest.read_bytes().splitlines()]
        records = []
        for ordinal, (index, entry) in enumerate(zip(expected, entries, strict=True)):
            step = frames[index]
            require(entry["index"] == ordinal and entry["status"] == "written" and entry["frame"] == index
                    and entry["version"] == int(step["version"])
                    and entry["timing"]["physicsTick"] == int(step["tick"])
                    and abs(entry["timeSeconds"] - float(step["time_s"])) < 1.e-6
                    and entry["depthMeters"] and entry["files"] == ["linear.exr"], (slot, ordinal, entry))
            image = manifest.parent / entry["path"] / "linear.exr"
            scanlines(image, 320, 180, 1, True, decode)
            records.append(dict(frame=index, version=entry["version"], seconds=entry["timeSeconds"],
                                tick=entry["timing"]["physicsTick"], image=digest(image)))
        tracks.append(records)
    require(tracks[0] == tracks[1], "Joint frozen delivery changed pixels, depth or sample identity")
    require(len({r["image"] for r in tracks[0]}) > 1, "Inconclusive camera motion")
    return tracks


def verify(run, replay, take, decode):
    original = read(run, take, decode)
    again = read(replay, take, decode)
    require(again == original, "Reloading the command tape changed shutter samples or EXR data")
    print("PASS named shutter replay", [len(track) for track in original], "files per recording")
    return original
