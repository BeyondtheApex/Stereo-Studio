"""Independent ray/sphere check for a visible, rigid sphere in stereo linear EXR depth.

Run in the offline photo environment with NumPy and OpenEXR. This deliberately
does not import the report projector, renderer, or a scene parser.
"""
from __future__ import annotations

import argparse
import csv
import json
import math
from pathlib import Path

import numpy as np
import OpenEXR


def rows(path):
    result = {}
    with path.open(encoding="utf-8-sig", newline="") as stream:
        for row in csv.DictReader(stream, strict=True):
            frame = int(row["frame"])
            if frame in result:
                raise ValueError(f"duplicate frame in {path}")
            result[frame] = row
    return result


def residuals(depth, radius, sphere, view, side):
    eye = np.array([float(view[f"{side}_eye_{k}"]) for k in "xyz"])
    vp = np.array([[float(view[f"{side}_vp_{r}{c}"]) for c in range(4)] for r in range(4)])
    inverse = np.linalg.inv(vp)
    delta = sphere - eye
    h, w = depth.shape
    if not np.all(np.isfinite(inverse)) or (w, h) != (int(view["width"]), int(view["height"])):
        raise ValueError("invalid extent or projection")
    if np.linalg.norm(delta) <= radius:
        raise ValueError("eye must be outside the sphere")
    # Reconstruct the near plane from NDC. Test pixel centres through the
    # inner 63% of the sphere radius, away from silhouette/coverage ambiguity.
    chunks, indices = [], []
    for y0 in range(0, h, 64):
        y1 = min(h, y0 + 64)
        y, x = np.mgrid[y0:y1, :w]
        clip = np.stack(((x+.5)*2/w-1, (y+.5)*2/h-1, np.zeros_like(x), np.ones_like(x)), axis=-1)
        plane = clip @ inverse.T
        rays = plane[:, :, :3]/plane[:, :, 3:] - eye
        rays /= np.linalg.norm(rays, axis=2, keepdims=True)
        t = rays @ delta
        root = t*t - delta@delta + radius**2
        inside = (root > (1-.63**2)*radius**2) & (t > 0)
        length = t[inside] - np.sqrt(root[inside])
        expected_z = (rays[inside] @ vp[3, :3]) * length
        actual = depth[y0:y1][inside]
        if not np.isfinite(actual).all() or np.any(actual <= 0):
            raise ValueError("invalid EXR depth at an interior sphere sample")
        chunks.append((actual - expected_z) * 1000)
        indices.append(np.flatnonzero(inside) + y0*w)
    return np.concatenate(chunks), np.concatenate(indices)


def shots(take):
    records = {}
    with (take / "manifest.jsonl").open(encoding="utf-8") as stream:
        for line in stream:
            record = json.loads(line)
            index = record["index"]
            if index in records or record["status"] != "written" or not record["depthMeters"]:
                raise ValueError(f"invalid control shot {index}")
            path = (take / record["path"] / "linear.exr").resolve(strict=True)
            if not path.is_relative_to(take.resolve()):
                raise ValueError("control EXR path outside take")
            records[index] = record, path
    return records


def paint_comparison(controls, base, image, layer, indices, matched, nearer):
    # Instantaneous and integrated captures can have different engine frame
    # numbers. Join on submission and verify tick, time, shutter and depth.
    def pixels(capture):
        values = capture.channels(layer)["RGBA"].pixels.reshape(-1,4)[indices,:3]
        if not np.isfinite(values).all():
            raise ValueError("non-finite colour in a sphere control")
        return values

    depth = image.channels(layer)["Z"].pixels
    colours = [pixels(image)]
    for variant, series in enumerate(controls):
        record, path = series[base["index"]]
        check = OpenEXR.File(str(path))
        header = check.header(layer)
        z = check.channels(layer)["Z"].pixels
        if (record["timing"]["physicsTick"] != base["timing"]["physicsTick"]
                or not math.isclose(record["timeSeconds"], base["timeSeconds"], abs_tol=1.e-10)
                or int(header["studioFrameId"]) != record["frame"]
                or int(header["studioWorldVersion"]) != record["version"]
                or header["view"] != image.header(layer)["view"]
                or record.get("shutter") != (base.get("shutter") if variant == 0 else None)
                or z.shape != depth.shape or z.tobytes() != depth.tobytes()):
            raise ValueError(f"control clock, shutter, eye or depth differs in {path}")
        colours.append(pixels(check))
    integrated_change = np.any(colours[0] != colours[1], axis=1)
    instant_change = np.any(colours[2] != colours[3], axis=1)
    return dict(matchedInstantChanges=int(instant_change[matched].sum()),
                nearerInstantChanges=int(instant_change[nearer].sum()),
                matchedIntegratedChanges=int(integrated_change[matched].sum()),
                nearerIntegratedChanges=int(integrated_change[nearer].sum()))


def inspect(take, views, metrics, radius, tolerance_mm, match_fraction, controls=()):
    results = []
    cameras, poses = rows(views), rows(metrics)
    with (take / "manifest.jsonl").open(encoding="utf-8") as stream:
        for line in stream:
            entry = json.loads(line)
            if entry["status"] != "written" or not entry["depthMeters"] or "linear.exr" not in entry["files"]:
                raise ValueError("every shot must have linear EXR with metric depth")
            f = entry["frame"]
            if f not in cameras or f not in poses:
                raise ValueError(f"missing camera or sphere pose at frame {f}")
            view, pose = cameras[f], poses[f]
            for key in ("tick", "version", "presentation", "presented"):
                if view[key] != pose[key]:
                    raise ValueError(f"view/metrics {key} mismatch at {f}")
            if (pose["prop_enabled"] != "1" or entry["version"] != int(view["version"])
                    or entry["timing"]["physicsTick"] != int(view["tick"])
                    or not math.isclose(float(view["time_s"]), entry["timeSeconds"], abs_tol=1.e-10)):
                raise ValueError(f"sphere absent or manifest clock mismatch at {f}")
            sphere = np.array([float(pose["prop_"+k]) for k in "xyz"])
            path = (take / entry["path"] / "linear.exr").resolve(strict=True)
            if not path.is_relative_to(take.resolve()):
                raise ValueError("EXR path outside take")
            image = OpenEXR.File(str(path))
            if len(image.parts) != 2:
                raise ValueError("expected two EXR parts")
            for layer, side in enumerate(("left", "right")):
                header = image.header(layer)
                depth_time = header["studioDepthTimeSeconds"] if "shutter" in entry else header["studioTimeSeconds"]
                if (header["view"] != side or int(header["studioFrameId"]) != f
                        or int(header["studioWorldVersion"]) != entry["version"]
                        or int(header["studioPhysicsTick"]) != int(view["tick"])
                        or not math.isclose(np.asarray(depth_time).item(), entry["timeSeconds"], abs_tol=1.e-10)):
                    raise ValueError(f"EXR view or anchor mismatch at {f}/{side}")
                error, indices = residuals(image.channels(layer)["Z"].pixels, radius, sphere, view, side)
                match = abs(error) <= tolerance_mm
                near = error < -tolerance_mm
                far = error > tolerance_mm
                # A nearer occluder is allowed only in a small part of this
                # fixture. A sample behind the analytic surface fails the test.
                ok = len(error) >= 16 and not far.any() and float(match.mean()) >= match_fraction
                changes = {}
                if controls:
                    changes = paint_comparison(controls, entry, image, layer, indices, match, near)
                    ok = ok and changes["matchedInstantChanges"] == match.sum() and not changes["nearerInstantChanges"]
                results.append(dict(frame=f, eye=side, samples=len(error), matches=int(match.sum()),
                                    nearer=int(near.sum()), farther=int(far.sum()), passed=bool(ok), **changes,
                                    peakMatchMm=float(abs(error[match]).max()) if match.any() else None,
                                    minimumMm=float(error.min()) if len(error) else None))
    if not results:
        raise ValueError("empty take")
    totals = {k:sum(r[k] for r in results) for k in results[0] if k.endswith("Changes")}
    return dict(radiusM=radius, toleranceMm=tolerance_mm, minimumMatchFraction=match_fraction, **totals,
                samples=sum(r["samples"] for r in results), matches=sum(r["matches"] for r in results),
                nearer=sum(r["nearer"] for r in results), farther=sum(r["farther"] for r in results),
                passed=all(r["passed"] for r in results), views=results)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("take", "views", "metrics"):
        parser.add_argument("--"+name, type=Path, required=True)
    parser.add_argument("--radius-m", type=float, required=True)
    parser.add_argument("--tolerance-mm", type=float, default=.25)
    parser.add_argument("--match-fraction", type=float, default=.9)
    parser.add_argument("--paint-check", nargs=3, type=Path, metavar=("RECOLOURED", "INSTANT", "INSTANT_RECOLOURED"),
                        help="Verify occlusion by changing only the prop colour in two additional shutter states")
    args = parser.parse_args()
    if not (0 < args.radius_m < math.inf and 0 < args.tolerance_mm < math.inf and 0 < args.match_fraction <= 1):
        parser.error("invalid radius, tolerance or match fraction")
    controls = [shots(path) for path in args.paint_check or ()]
    result = inspect(args.take, args.views, args.metrics, args.radius_m, args.tolerance_mm, args.match_fraction, controls)
    print(json.dumps(result, allow_nan=False, indent=2))
    raise SystemExit(0 if result["passed"] else 1)
