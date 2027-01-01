"""Compare two trusted, fixed-step under-pressure captures at matching native camera anchors.

The active scene must exercise pressure and include an idle control. The reference
must run without pressure. This fixture checks the offline contact effect, not FPS.
"""
from __future__ import annotations

import argparse
import csv
from collections import defaultdict
import json
import math
from pathlib import Path

import numpy as np

SIDES = ("left", "right")
SUMS = ("changedRGB", "changedZ", "significantZ", "significantZWithRGB", "validityFlips", "beyondExtent")


def require(check, message):
    if not check:
        raise ValueError(message)


def records(root, filename):
    with (root/filename).open(encoding="utf8", newline="") as stream:
        yield from csv.DictReader(stream)


def indexed(root, filename):
    result = {}
    for record in records(root, filename):
        frame = int(record["frame"])
        require(frame not in result, f"duplicate frame {frame} in {root/filename}")
        result[frame] = record
    require(result, f"missing observations in {root/filename}")
    return result


def cameras(root):
    paths = list((root/"camera").glob("*/manifest.jsonl"))
    require(len(paths) == 1, f"{root}: expected exactly one camera take")
    manifest = paths[0]
    photos = {}
    with manifest.open(encoding="utf8") as stream:
        for line in stream:
            entry = json.loads(line)
            frame = int(entry["frame"])
            require(frame not in photos and entry["index"] == len(photos) and entry["status"] == "written"
                    and "shutter" not in entry and entry["depthMeters"] and entry["eyes"] == list(SIDES)
                    and "linear.exr" in entry["files"], f"{root}: expected consecutive instant stereo photos with Z")
            path = (manifest.parent/entry["path"]/"linear.exr").resolve(strict=True)
            require(path.is_relative_to(manifest.parent.resolve()), "path outside take")
            photos[frame] = entry, path
    require(photos, f"no photos in {manifest}")
    return photos


def regions(root, poses):
    right, other = defaultdict(dict), []
    for row in records(root, "fingers.csv"):
        f = int(row["frame"])
        require(f in poses and poses[f]["tick"] == row["tick"]
                and math.isclose(float(row["time_s"]), float(poses[f]["time_s"]), abs_tol=2.e-6),
                f"{root}: region clock mismatch at {f}")
        if row["name"] != "$lead" or row["hand"] != "right":
            other.append(row)
            continue
        require(row["digit"] not in right[f], f"{root}: duplicate region at {f}")
        right[f][row["digit"]] = row
    require(right.keys() == poses.keys(), f"{root}: missing right hand measurements")
    result = {}
    for f, samples in right.items():
        require(len(samples) == 6, f"{root}: incomplete right hand at {f}")
        states = {(s["pressure_path"], float(s["pressure_strength"])) for s in samples.values()}
        require(len(states) == 1, f"{root}: inconsistent pressure at {f}")
        mode, strength = states.pop()
        require((mode == "idle" and strength == 0.) or (mode in ("sparse","full") and 0 < strength <= 1),
                f"{root}: unexpected pressure state at {f}")
        area = math.fsum(float(s["within_025_mm2"]) for s in samples.values())
        require(math.isfinite(area) and area >= 0., f"{root}: invalid near area")
        result[f] = dict(path=mode, strength=strength, within025Mm2=area)
    return result, other


def check_controls(active, reference, radius):
    program = json.loads((active/"practice.ir.json").read_text(encoding="utf8"))
    baseline = json.loads((reference/"practice.ir.json").read_text(encoding="utf8"))
    physics = program["world"]["physics"]
    require(radius == physics["prop"]["radius"] and "pressure" in physics["hand"],
            "wrong radius or missing pressure in active IR")
    del physics["hand"]["pressure"]
    program["tracks"] = [t for t in program["tracks"] if t["target"] != "contact.pressure"]
    require(program == baseline, "reference IR must differ only in hand pressure")
    for file in ("actors.csv", "events.jsonl", "input.jsonl", "views.csv"):
        require((active/file).read_bytes() == (reference/file).read_bytes(), f"control mismatch in {file}")
    poses = indexed(active, "frames.csv")
    views = indexed(active, "views.csv")
    control = indexed(reference, "frames.csv")
    require(views.keys() == poses.keys() == control.keys(), "inconsistent frame set")
    fields = ("frame tick version time_s presentation presented sample_s input_s animation_s sim_s "
              "hand_x hand_y hand_z prop_x prop_y prop_z grip grabbed body_id prop_enabled photo").split()
    for f, pose in poses.items():
        require(all(pose[key] == control[f][key] for key in fields) and pose["prop_enabled"] == "1",
                f"pose or timing control mismatch at {f}")
        require(all(views[f][key] == pose[key] for key in ("tick","version","presentation","presented")),
                f"view disagrees with physics at {f}")
    on, off = (regions(root, poses) for root in (active, reference))
    require(on[1] == off[1], "unrelated hand geometry differs")
    require(all(v["path"] == "idle" for v in off[0].values()), "reference has active pressure")
    return poses, views, on[0], off[0]


def distances(matrix, selected, center, *planes):
    """Invert (x_clip, y_clip, w_clip) in metres, where w_clip is positive axial Z."""
    h, w = selected.shape
    y, x = np.where(selected)
    raster = np.stack((2*(x+.5)/w-1, 2*(y+.5)/h-1, np.ones(len(x))), axis=1)
    rows = matrix[[0,1,3]]
    inverse = np.linalg.inv(rows[:, :3]).T
    best = np.full(len(x), np.inf)
    for z in planes:
        t = z[selected]
        point = (t[:,None]*raster-rows[:,3]) @ inverse
        best = np.minimum(best, np.where(t > 0, np.linalg.norm(point-center, axis=1), np.inf))
    return best


def compare_pixels(primary, control, matrix, center, radius_m, extent_mm, epsilon_mm):
    (colour, z), (base, depth) = primary, control
    require(colour.shape == base.shape == (*z.shape, 4) and z.shape == depth.shape and z.ndim == 2,
            "incompatible dimensions")
    require(all(np.isfinite(field).all() for field in (colour,z,base,depth))
            and np.all(z >= 0) and np.all(depth >= 0), "invalid colour or Z")
    require(np.array_equal(colour[:,:,3], base[:,:,3]), "alpha differs")
    rgb = np.any(colour[:,:,:3] != base[:,:,:3], axis=2)
    change = z != depth
    flips = (z > 0) != (depth > 0)
    significant = flips | (np.abs(z-depth) > epsilon_mm*.001)
    overlap = rgb & significant
    bits = (np.array_equal(colour.view(np.uint16), base.view(np.uint16))
            and np.array_equal(z.view(np.uint32), depth.view(np.uint32)))
    summary = dict(identicalBits=bits, changedRGB=int(rgb.sum()), changedZ=int(change.sum()), validityFlips=int(flips.sum()),
                   significantZ=int(significant.sum()), significantZWithRGB=int(overlap.sum()), beyondExtent=0)
    if significant.any():
        shell = (distances(matrix, significant, center, z, depth) - radius_m)*1000
        y, x = np.where(significant)
        far = int(np.argmax(shell))
        summary.update(beyondExtent=int((shell > extent_mm).sum()), maxShellMm=float(shell[far]),
                       maxShellXY=[int(x[far]), int(y[far])],
                       medianShellMm=float(np.median(shell)), p95ShellMm=float(np.quantile(shell, .95)),
                       changedBoundsXYXY=[int(x.min()), int(y.min()), int(x.max()+1), int(y.max()+1)])
    return summary


def planes(photo, entry, view, layer):
    key = SIDES[layer]
    header = photo.header(layer)
    require(len(photo.parts) == 2 and header["view"] == header["name"] == key
            and int(header["studioFrameId"]) == entry["frame"]
            and int(header["studioWorldVersion"]) == entry["version"] == int(view["version"])
            and int(header["studioPhysicsTick"]) == entry["timing"]["physicsTick"] == int(view["tick"])
            and np.asarray(header["studioTimeSeconds"]).item() == entry["timeSeconds"] == float(view["time_s"])
            and np.asarray(header["studioSampleSeconds"]).item() == entry["timing"]["sampleSeconds"] == entry["timeSeconds"]
            and "studioExposureIndex" not in header
            and header["studioDepthUnits"] == "metres, positive axial, zero invalid",
            f"EXR view, clock or units mismatch at {key} {entry['frame']}")
    channels = photo.channels(layer)
    rgb, z = channels["RGBA"].pixels, channels["Z"].pixels
    require(z.shape == (int(view["height"]), int(view["width"])) == (entry["height"],entry["width"])
            and z.dtype == np.float32 and rgb.dtype == np.float16,
            "expected native stereo raster with RGBA16F and FLOAT Z")
    return rgb, z


def run(active, reference, radius_m, extent_mm=14., epsilon_mm=.01):
    import OpenEXR
    require(all(0 < x < math.inf for x in (radius_m, extent_mm, epsilon_mm)), "invalid radius or tolerance")
    poses, views, on, off = check_controls(active, reference, radius_m)
    photos, controls = map(cameras, (active, reference))
    require(photos.keys() == controls.keys() == {f for f, r in poses.items() if r["photo"] == "1"},
            "missing or shifted photo")
    result = []
    for f, (entry, path) in photos.items():
        base, other = controls[f]
        pose, view = poses[f], views[f]
        enabled = on[f]["path"] != "idle"
        center = np.array([float(pose["prop_"+k]) for k in "xyz"])
        area = on[f]["within025Mm2"] - off[f]["within025Mm2"]
        with OpenEXR.File(str(path)) as a, OpenEXR.File(str(other)) as b:
            for layer, eye in enumerate(SIDES):
                matrix = np.array([[float(view[f"{eye}_vp_{r}{c}"]) for c in range(4)] for r in range(4)])
                changes = compare_pixels(planes(a,entry,view,layer), planes(b,base,view,layer),
                                         matrix,center,radius_m,extent_mm,epsilon_mm)
                ok = (changes["significantZWithRGB"] > 0 and area > 0. if enabled else
                      changes["identicalBits"] and area == 0.)
                result.append(dict(frame=f, tick=int(pose["tick"]), eye=eye, pressure=enabled,
                                   deltaAreaMm2=area, passed=ok, **on[f], **changes))
    require({r["pressure"] for r in result} == {True,False}, "expected both idle and active photo controls")
    totals = {field:sum(v[field] for v in result) for field in SUMS}
    return dict(passed=all(v["passed"] for v in result), radiusM=radius_m, extentMm=extent_mm,
                epsilonMm=epsilon_mm, activePairs=sum(v["pressure"] for v in result)//2,
                idlePairs=sum(not v["pressure"] for v in result)//2, total=totals, eyes=result)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("active", "reference"):
        parser.add_argument("--"+name, type=Path, required=True)
    parser.add_argument("--radius-m", type=float, required=True)
    parser.add_argument("--extent-mm", type=float, default=14.)
    parser.add_argument("--epsilon-mm", type=float, default=.01)
    args = parser.parse_args()
    report = run(**vars(args))
    print(json.dumps(report, allow_nan=False, indent=2))
    raise SystemExit(0 if report["passed"] else 1)
