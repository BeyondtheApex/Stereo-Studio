"""Package a trusted under-pressure IR and two controls. Compare real EXR and Bayer data.

Requires a local Vulkan GPU, the existing Release player and the offline photo
environment with NumPy, OpenEXR and tifffile. Runs no Node or shader compiler.
"""
from __future__ import annotations

import argparse
import copy
import csv
import json
import os
from pathlib import Path
import subprocess

import numpy as np
import OpenEXR
import tifffile

from relocate import ROOT, b, isolated_environment


def variants(source):
    scene = b.program(source.read_bytes())
    b.check("shading" not in scene and "skinPressure" in b.native_stages(scene),
            "Expected the built-in under-pressure scene")
    yield "under-pressure", source.read_bytes()
    zero = copy.deepcopy(scene)
    zero["world"]["physics"]["hand"]["pressure"]["strength"] = 0
    yield "strength-zero", json.dumps(zero).encode()
    del zero["world"]["physics"]["hand"]["pressure"]
    zero["tracks"] = [t for t in zero["tracks"] if t["target"] != "contact.pressure"]
    yield "no-pressure", json.dumps(zero).encode()


def record(name, data, folder, work, binary, sdk):
    ir = folder / f"{name}.ir.json"
    ir.write_bytes(data)
    # Use the verified player directory directly. ZIP relocation and source
    # equality are covered by relocate.py. Keep performance logs outside it.
    package = folder / (name + " 播放器")
    info = b.build(package, ir, binary, work, sdk)
    needed = name != "no-pressure"
    shaders = json.loads((package / "spv/templates.json").read_bytes())["entries"]
    b.check(("skinPressure" in shaders) == needed, "Incorrect native shader selection")
    output = folder / name
    output.mkdir()
    args = [package / b.APP, "--headless", "--fps", "30", "--frames", "91", "--photo-every", "15",
            "--size", "448x252", "--shadow", "512", "--exact", "--capture", "camera", "--depth",
            "--metrics", "frames.csv", "--views", "views.csv", "--events", "events.jsonl",
            "--actors", "actors.csv", "--mesh-audit", "mesh.csv", "--input-log", "input.jsonl"]
    result = subprocess.run(args, cwd=output, env=isolated_environment(), timeout=90, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    (output/"engine.log").write_bytes(result.stdout)
    b.check(result.returncode == 0 and b"photos submitted=7 written=7 dropped=0 failed=0" in result.stdout
            and b"Vulkan errors=0 warnings=0 loader=0" in result.stdout, f"Playback failed in {output}")
    b.check(b.verify(package) == info, "Playback changed the package")
    return output


def poses(directory):
    with (directory / "frames.csv").open(newline="", encoding="utf-8") as stream:
        keys = ("frame", "tick", "time_s", "hand_x", "hand_y", "hand_z", "prop_x", "prop_y", "prop_z",
                "grabbed", "grip")
        return [tuple(row[k] for k in keys) for row in csv.DictReader(stream)]


def shots(directory):
    path, = (directory / "camera").glob("*/manifest.jsonl")
    result = []
    for line in path.read_text(encoding="utf8").splitlines():
        row = json.loads(line)
        b.check(row["status"] == "written" and row["depthMeters"] and row["eyes"] == ["left", "right"],
                "Missing stereo depth or eye")
        result.append((row["frame"], row["version"], path.parent/b.checked_name(row["path"])))
    b.check([r[0] for r in result] == list(range(0, 91, 15)), "Unexpected sampling grid")
    return result


def compare(directories):
    for filename in ("actors.csv", "views.csv", "events.jsonl", "input.jsonl"):
        b.check(len({b.sha(d/filename) for d in directories}) == 1, f"Changed {filename}")
    baseline, zero, plain = directories
    b.check(poses(baseline) == poses(zero) == poses(plain), "Pressure changed rigid poses")
    meshes = [b.sha(d/"mesh.csv") for d in directories]
    b.check(meshes[0] != meshes[1] == meshes[2], "Surface witness control failed")
    records = []
    for group in zip(*(shots(d) for d in directories), strict=True):
        frame, version, raw = group[0]
        b.check(all(pair[:2] == (frame,version) for pair in group), "Different photo anchors")
        off, default = group[1][2], group[2][2]
        for filename in ("linear.exr", "left.dng", "right.dng", "left.png", "right.png"):
            b.check(b.sha(off/filename) == b.sha(default/filename), f"Zero-strength change at {frame}/{filename}")
        on, control = (OpenEXR.File(str(d/"linear.exr")) for d in (raw,off))
        for layer, eye in enumerate(("left", "right")):
            for image in (on, control):
                header = image.header(layer)
                b.check(header["view"] == eye and int(header["studioFrameId"]) == frame
                        and int(header["studioWorldVersion"]) == version, "Wrong EXR view or version")
            a, b0 = on.channels(layer), control.channels(layer)
            colour = np.any(a["RGBA"].pixels != b0["RGBA"].pixels, axis=2)
            depth = a["Z"].pixels != b0["Z"].pixels
            x, y = (tifffile.imread(str(d/f"{eye}.dng")) for d in (raw, off))
            b.check(depth.shape == colour.shape == x.shape == y.shape == (252,448), "Mismatched dimensions")
            counts = dict(colourPixels=int(colour.sum()), zPixels=int(depth.sum()), dngPixels=int((x != y).sum()))
            b.check(all((count > 0) == (frame >= 30) for count in counts.values()),
                    f"Unexpected response at frame {frame}/{eye}: {counts}")
            records.append(dict(frame=frame, eye=eye, **counts))
    return dict(samples=records, **{key:sum(r[key] for r in records) for key in counts})


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--program", type=Path, default=ROOT / "creation/under-pressure.ir.json")
    p.add_argument("--work", type=Path, default=Path(os.getenv("FRAME_WORK", ROOT.parent/"engine-work")))
    p.add_argument("--bin", type=Path)
    p.add_argument("--out", type=Path, required=True)
    args = p.parse_args()
    root, work = args.out.resolve(), args.work.resolve()
    binary = (args.bin or work/"build/studio/bin").resolve(strict=True)
    sdk = b.sdk_for(binary)
    root.mkdir(parents=True, exist_ok=False)
    directories = [record(name, code, root, work, binary, sdk) for name, code in variants(args.program)]
    report = compare(directories)
    (root/"report.json").write_text(json.dumps(report, indent=2)+"\n", encoding="utf8")
    print({k:v for k,v in report.items() if k != "samples"})


if __name__ == "__main__":
    main()
