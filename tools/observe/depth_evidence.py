"""Optional anchor-depth evidence sampled at projected points in a camera take."""
from __future__ import annotations

from collections import Counter
import json
import math

import numpy as np

from motion import SIDES, number
from metrics import Source

FIELDS = ("status", "center", "pixelX", "pixelY", "observedM", "deltaMm", "minDeltaMm", "maxDeltaMm",
          "validPixels", "pixels")
LABELS = {"nearer": "前方另有表面", "farther": "深度在点后方", "compatible": "邻域深度相符",
          "mixed": "边缘或深度混合", "invalid": "中心深度无效", "outside": "视锥外", "unavailable": "无深度"}


def classify(z, point, tolerance):
    if point["status"] != "inside":
        return {"status": "outside"}
    if z is None:
        return {"status": "unavailable"}
    x, y = math.floor(point["x"]), math.floor(point["y"])
    result = dict(pixelX=x, pixelY=y)
    center = float(z[y, x])
    if not math.isfinite(center) or center <= 0:
        return dict(result, status="invalid")
    region = z[max(0, y-1):y+2, max(0, x-1):x+2].astype(np.float64)
    valid = region[np.isfinite(region) & (region > 0)]
    deltas = 1000 * (point["w"] - valid)
    lo, hi = float(deltas.min()), float(deltas.max())
    state = "mixed"
    if valid.size == region.size:
        if lo > tolerance:
            state = "nearer"
        elif hi < -tolerance:
            state = "farther"
        elif -tolerance <= lo and hi <= tolerance:
            state = "compatible"
    delta = 1000*(point["w"]-center)
    relation = "nearer" if delta > tolerance else "farther" if delta < -tolerance else "compatible"
    return dict(result, status=state, center=relation, observedM=center, deltaMm=delta, minDeltaMm=lo,
                maxDeltaMm=hi, validPixels=valid.size, pixels=region.size)


class Anchors:
    def __init__(self, audit):
        self.audit = audit
        threshold = audit.options.depth_tolerance_mm
        self.limit = threshold if threshold is not None else 1.
        self.counts = {side:Counter() for side in SIDES}
        self.report = dict(toleranceMm=self.limit, eligible=0, loaded=0, missing=0, excluded=0,
                           integrated=0, perEye=self.counts)
        self.root = audit.options.input.resolve()
        self.planes = {}
        self.paint = {}
        self.control = None
        if audit.options.prop_control:
            self.control = Source.open(audit.options.prop_control)
            if self.control.gaps or self.control.frames.keys() != audit.images.keys():
                raise ValueError("--prop-control needs the same written frame set without gaps")
            if any(x.shutter is not None for g in (self.control.frames,audit.images) for x in g.values()):
                raise ValueError("--prop-control requires instant captures")
            self.report["controls"] = dict(matched=0,excluded=0)
        self.module = None

    def check_header(self, header, view, shot):
        side = header["view"]
        if side not in SIDES or side != header["name"]:
            raise ValueError("wrong eye name")
        if (int(header["studioFrameId"]) != view["engineFrame"]
                or int(header["studioWorldVersion"]) != view["version"]
                or int(header["studioPhysicsTick"]) != view["tick"]):
            raise ValueError("frame, version or physics tick mismatch")
        fields = {"studioTimeSeconds": "timeSeconds", "studioSampleSeconds": "timeSeconds",
                  "studioDepthTimeSeconds": "timeSeconds"}
        for field in ("inputSeconds", "animationSeconds", "simulationSeconds", "displaySeconds"):
            key = "studio" + field[0].upper() + field[1:]
            if key in header:
                fields[key] = field
        for key, field in fields.items():
            if key == "studioDepthTimeSeconds" and shot.shutter is None:
                continue
            value = number(np.asarray(header[key]).item())
            if view[field] is None or not math.isclose(value, view[field], abs_tol=1.e-10, rel_tol=1.e-12):
                raise ValueError(f"wrong {key}")
        if "studioPredictedDisplayNs" in header and int(header["studioPredictedDisplayNs"]) != view["predictedDisplayNs"]:
            raise ValueError("wrong predicted display nanoseconds")
        if shot.shutter is not None:
            if int(header["studioExposureIndex"]) != shot.shutter["exposureIndex"]:
                raise ValueError("exposure index mismatch")
            if "studioShutter" in header and json.loads(header["studioShutter"]) != shot.shutter:
                raise ValueError("exposure taps mismatch")
        elif {"studioExposureIndex", "studioDepthTimeSeconds", "studioShutter"} & header.keys():
            raise ValueError("composite EXR paired with an instant image")
        lo, hi = header["dataWindow"]
        if (tuple(lo) != (0, 0) or tuple(hi) != tuple(s-1 for s in view["size"])
                or header["studioDepthUnits"] != "metres, positive axial, zero invalid"):
            raise ValueError("wrong raster origin, dimensions or units")
        channels = {c.name for c in header["channels"]}
        if "Z" not in channels or not channels <= set("RGBAZ"):
            raise ValueError("unexpected channel list or missing Z")
        return side

    def load(self, sample, shot, folder):
        if shot.depth is None:
            raise ValueError("no native Z plane in control")
        path = shot.depth.resolve(strict=True)
        if not path.is_relative_to(folder):
            raise ValueError("EXR outside take")
        # Bound a read to this take's one or two native 2-D view parts.
        with self.module.File(str(path), header_only=True) as headers:
            if not 1 <= len(headers.parts) <= 2:
                raise ValueError("expected one or two EXR views")
            sides = [self.check_header(headers.header(i), sample, shot) for i in range(len(headers.parts))]
            if len(set(sides)) != len(sides):
                raise ValueError("duplicate EXR eye")
            if "left" not in sides or (shot.right is not None and "right" not in sides):
                raise ValueError("missing EXR eye for saved preview")
        planes, colours = {}, {}
        with self.module.File(str(path)) as contents:
            for i, side in enumerate(sides):
                channels = contents.channels(i)
                raw = channels["Z"].pixels
                if raw.shape != sample["size"][::-1] or raw.dtype != np.float32:
                    raise ValueError("expected a full-resolution FLOAT Z channel")
                planes[side] = raw
                if self.control and "RGBA" in channels:
                    colours[side] = channels["RGBA"].pixels
        return planes,colours

    def compare(self, sample, shot, colours):
        control = self.control.frames[sample["engineFrame"]]
        for key in ("time","version","timing","submission"):
            if getattr(shot,key) != getattr(control,key):
                raise ValueError(f"control manifest disagrees on {key}")
        planes,painted = self.load(sample,control,self.control.path)
        if planes.keys() != self.planes.keys():
            raise ValueError("control eye set differs")
        for side,z in planes.items():
            if not np.array_equal(z.view(np.uint32),self.planes[side].view(np.uint32)):
                raise ValueError(f"control {side} Z differs")
            a,b = colours[side],painted[side]
            if any(c.shape != (*z.shape,4) or c.dtype != np.float16 or not np.isfinite(c).all()
                   for c in (a,b)):
                raise ValueError("expected finite native RGBA16F colour")
            if not np.array_equal(a[:,:,3], b[:,:,3]):
                raise ValueError("control alpha differs")
            self.paint[side] = np.any(a[:,:,:3] != b[:,:,:3],axis=2)

    def begin(self, sample):
        self.planes.clear()
        self.paint.clear()
        frame = sample["engineFrame"]
        image = self.audit.image_id(frame)
        if image is None:
            return
        if image != frame:
            raise ValueError("depth requires an exact camera anchor")
        shot = self.audit.images[image]
        self.report["eligible"] += 1
        if shot.depth is None:
            if shot.depth_declared or self.control:
                self.report["excluded"] += 1
                self.audit.issue("depth_mismatch", frame, source="view_depth",
                                 error="missing declared depth or source Z for colour control")
            else:
                self.report["missing"] += 1
            return
        if self.module is None:
            try:
                import OpenEXR
            except ImportError as exc:
                raise ValueError("--view-depth needs the optional OpenEXR Python package") from exc
            self.module = OpenEXR
        try:
            self.planes,colours = self.load(sample,shot,self.root)
        except (OSError, KeyError, RuntimeError, ValueError, TypeError, IndexError, OverflowError) as exc:
            self.planes.clear()
            self.report["excluded"] += 1
            self.audit.issue("depth_mismatch", frame, source="view_depth", error=str(exc), path=str(shot.depth))
            return
        self.report["loaded"] += 1
        self.report["integrated"] += int(shot.shutter is not None)
        if self.control:
            try:
                self.compare(sample,shot,colours)
            except (OSError, KeyError, RuntimeError, ValueError, TypeError, IndexError, OverflowError) as exc:
                self.paint.clear()
                self.report["controls"]["excluded"] += 1
                self.audit.issue("prop_control_mismatch",frame,source="prop_control",error=str(exc))
                return
            self.report["controls"]["matched"] += 1

    def measure(self, positions):
        if not self.planes:
            return
        for points in positions.values():
            for side, point in points.items():
                sample = classify(self.planes.get(side), point, self.limit)
                point["depth"] = sample
                self.counts[side][sample["status"]] += 1
