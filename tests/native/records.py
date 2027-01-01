"""Reference geometry has no DLL, IPC, compute shader or dependency on the adapter."""
from collections import Counter
from hashlib import sha256
import json
import os
from pathlib import Path
import struct
import subprocess


def require(condition, details):
    if not condition:
        raise AssertionError(details)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def eyes(folder, frame):
    return [digest(folder/f"f{frame:06}{suffix}.png") for suffix in ("", "-right")]


def fixed_geometry(spec, value):
    vertices = next(x for x in spec["compute"]["buffers"] if x["name"] == "vertices")
    words = []
    for x, y in ((-0.125, -0.0625), (0.125, -0.0625), (0, 0.0625)):
        floats = (x + value/64 - 0.375, y + 1.5, 1, 0,
                  0, 0, 1, 0, 1, 0, 0, 1, 0.125, 0.875, 0.25, 0.625)
        words.extend(struct.unpack("<16I", struct.pack("<16f", *floats)))
    region = dict(resource="vertices", offset=0, bytes=4*len(words))
    spec["compute"].update(
        buffers=[dict(vertices, name="source", life="static", words=words), vertices],
        steps=[dict(op="copy", name="publish", target=region, source=dict(region, resource="source"))],
        draws=[dict(name="reference", vertices=region)])
    return spec


def reference(player, folder, value):
    spec = fixed_geometry(json.loads((folder/"producer/base.ir.json").read_bytes()), value)
    doc = folder/f"reference-{value}.ir.json"
    doc.write_text(json.dumps(spec), encoding="utf8")
    path = folder/f"reference-{value}"
    run = subprocess.run([player, "--headless", "--program", doc, "--preset", "live", "--time", "0",
                          "--size", "320x180", "--shadow", "256", "--workers", "2", "--validate", "--paused",
                          "--frames", "1", "--interpolate-physics", "--no-capture", "--sequence", path],
                         cwd=folder, timeout=40, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                         env=dict(os.environ, VK_LAYER_VALIDATE_SYNC="1"))
    doc.with_suffix(".log").write_bytes(run.stdout)
    require(run.returncode == 0 and b"Vulkan errors=0 warnings=0" in run.stdout, run.stdout[-1200:])
    return eyes(path, 0)


def verify(player, folder):
    log = (folder/"session.log").read_text(encoding="utf8")
    records = [dict((k, int(v)) for k, v in (entry.split("=") for entry in line.split()[1:]))
               for line in log.splitlines() if line.startswith("gpu_records ")]
    require(len(records) == log.count("submissions=1 draws=") == 240, "Expected one import per displayed frame")
    replies = json.loads((folder/"proof.json").read_bytes())
    accepted = [(p["epoch"], p["receipt"]) for p in replies if p["result"] == "applied" and "receipt" in p]
    require(len(accepted) == 4, "Missing command receipts")
    changes = {r["frame"]: (e, r["sequence"], v) for (e, r), v in zip(accepted, (17, 35, 1, 27), strict=True)}
    require(len(changes) == 4, "Commands should arrive on separate boundaries")
    baseline = {v: reference(player, folder, v) for v in (0, 17, 35, 1, 27)}
    require(len({v for pair in baseline.values() for v in pair}) == 10, "Inconclusive reference")
    layers = folder/"run/layers"
    require(len(list(layers.glob("*.png"))) == 480, "Missing stereo layers")
    seen, uploads, versions = Counter(), Counter(), {}
    epoch, seq, value = 1, 0, 0
    world = records[0]["world"]
    for i, row in enumerate(records):
        if row["generation"] != epoch:
            require(row["generation"] == epoch+1 == 2 and row["world"] != world, row)
            epoch, seq, value, world = 2, 0, 0, row["world"]
        if i in changes:
            expected, seq, value = changes[i]
            require(epoch == expected, (expected, row))
        require(row["frame"] == i and row["generation"] == epoch and row["sequence"] == seq and
                row["world"] == world and row["stride"] == 16 and row["count"] == int(bool(seq)) and
                row["reserved"] == records[0]["reserved"] and bool(row["sample_ns"]) == bool(seq), row)
        slots, rem = divmod(row["reserved"], row["stride"])
        require(slots and not rem, "Unexpected page size")
        slot = i % slots
        before = versions.get(slot, (0, 0))
        versions[slot] = (epoch, seq)
        needed = 0 if before == versions[slot] else (16 if seq else (4 if before[1] else 0))
        require(row["upload"] == needed, (before, needed, row))
        uploads[needed] += 1
        seen[value] += 1
        actual = eyes(layers, i)
        require(actual == baseline[value], ("Frame, value, actual eyes, expected", i, value, actual, baseline[value]))
    require(set(seen) == set(baseline) and epoch == 2, "Missing state")
    evidence = dict(player=digest(player), program=digest(folder/"producer/base.ir.json"),
                    replies=digest(folder/"proof.json"), trace=digest(folder/"session.log"),
                    layers=2*len(records), frames=seen, uploads=uploads, references=baseline)
    (folder/"stereo.json").write_text(json.dumps(evidence, indent=2), encoding="utf8")
    print("Exact stereo layers", evidence["layers"], "frames per value", dict(seen), "upload histogram", dict(uploads))
