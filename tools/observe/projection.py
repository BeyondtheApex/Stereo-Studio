"""Map world landmarks to the exact raster of each eye. No compositor or visibility assumptions."""
from __future__ import annotations

from collections import Counter, defaultdict
import math

import numpy as np
from PIL import Image, ImageDraw

import media
import depth_evidence
from motion import SIDES, approximately, distance, flag, natural, number, vector, write_table

FIELDS = ("frame presentation presented epoch version tick time_s input_s animation_s simulation_s "
          "display_s xr_predicted_ns width height headset near_m far_m focus_m convergence_m").split()
for _side in SIDES:
    FIELDS += [f"{_side}_eye_{a}" for a in "xyz"]
    FIELDS += [f"{_side}_vp_{r}{c}" for r in range(4) for c in range(4)]


def camera(row, side, near, far):
    point = vector(row, side + "_eye")
    matrix = np.array([[number(row[f"{side}_vp_{r}{c}"]) for c in range(4)] for r in range(4)])
    # RH perspective in metres, Vulkan zero-to-one depth. Verify the eye,
    # optical direction and clipping distances independently of the FOV shift.
    if np.abs(matrix).max() > 1.e15 or max(map(abs, point)) > 1.e12:
        raise ValueError("implausible camera transform")
    forward = matrix[3, :3]
    at_eye = matrix @ (*point, 1.)
    if (np.linalg.matrix_rank(matrix) != 4 or abs(np.linalg.norm(forward) - 1.) > 1.e-4
            or max(abs(at_eye[[0, 1, 3]])) > 2.e-5 * max(1., math.hypot(*point))):
        raise ValueError(f"invalid {side} eye or world-to-clip matrix, expected row-first suffixes")
    for depth, target in ((near, 0.), (far, far)):
        z = at_eye[2] + depth * (matrix[2, :3] @ forward)
        if abs(z - target) > 2.e-5 * max(1., depth, math.hypot(*point)):
            raise ValueError(f"inconsistent {side} near/far clip distances")
    return point, matrix.tolist()


def project(matrix, point, extent):
    x, y, z, w = (r[0]*point[0] + r[1]*point[1] + r[2]*point[2] + r[3] for r in matrix)
    if not all(map(math.isfinite, (x, y, z, w))):
        raise ValueError("projection outside finite range")
    if w <= 0:
        return dict(status="behind", w=w)
    if z < 0:
        return dict(status="near", w=w)
    if z > w:
        return dict(status="far", w=w)
    width, height = extent
    # A positive Vulkan viewport height puts NDC -1 at the top edge. Y has
    # already been inverted by the projection. Pixel centres use n + 0.5.
    u, v = (.5 + .5*x/w) * width, (.5 + .5*y/w) * height
    if not math.isfinite(u) or not math.isfinite(v):
        raise ValueError("projection outside finite raster coordinates")
    status = "inside" if 0 <= u < width and 0 <= v < height else "outside"
    return dict(status=status, x=u, y=v, w=w, z=z/w)


class Views:
    def __init__(self, audit, size):
        self.audit = audit
        self.size = size
        self.clocks = {}
        self.samples = {}
        self.landmarks = defaultdict(list)
        self.priority = []
        self.best = {}
        self.next_presentation = None
        self.depth = depth_evidence.Anchors(audit) if audit.options.view_depth else None

    def load(self):
        if not self.audit.metrics:
            self.audit.mapping_source = "views"
            if not self.audit.take:
                self.audit.report["imageIdentity"] = "presentation"
        self.audit.load("views", FIELDS, self.observe)

    def check(self, frame, name, actual, expected, close=False):
        if expected is None or (approximately(actual, expected) if close and actual is not None else actual == expected):
            return
        self.audit.issue("view_mismatch", frame, source="views", field=name, expected=expected, observed=actual)

    def observe(self, f, row):
        if f in self.samples:
            raise ValueError(f"duplicate view frame {f}")
        audit = self.audit
        size = natural(row["width"]), natural(row["height"])
        epoch, version = natural(row["epoch"]), natural(row["version"])
        if version >= 1 << 64 or not 0 < min(size) <= max(size) <= 8192:
            raise ValueError("invalid raster dimensions or version")
        self.check(f, "versionFrame", version, (epoch << 40) | f)
        presentation, presented, headset = natural(row["presentation"]), flag(row["presented"]), flag(row["headset"])
        display = number(row["display_s"]) if row["display_s"] else None
        predicted = int(row["xr_predicted_ns"]) if row["xr_predicted_ns"] else None
        if presented != (display is not None) or headset != (predicted is not None):
            raise ValueError("display and OpenXR clocks must correspond to presented and headset states")
        if predicted is not None and not -(1 << 63) <= predicted < (1 << 63):
            raise ValueError("invalid predicted display nanoseconds")
        if self.next_presentation is not None and f - 1 in self.samples:
            self.check(f, "nextPresentation", presentation, self.next_presentation)
        self.next_presentation = presentation + int(presented)
        near, far, focus = (number(row[k]) for k in ("near_m", "far_m", "focus_m"))
        convergence = number(row["convergence_m"]) if row["convergence_m"] else None
        if not (0 < near < far and focus >= 0) or (headset != (convergence is None)) or (
                convergence is not None and convergence <= 0):
            raise ValueError("invalid clip, focus or convergence distances")
        eyes, matrices = zip(*(camera(row, side, near, far) for side in SIDES))
        base = audit.align(f, row, "views", epoch)
        clocks = dict(presented=presented, presentation=presentation, version=version, display_s=display,
                      input_s=number(row["input_s"]), animation_s=number(row["animation_s"]),
                      sim_s=number(row["simulation_s"]), sample_s=number(row["time_s"]),
                      xr_predicted_ns=predicted)
        if audit.metrics:
            for k, v in clocks.items():
                # The metrics convention for desktop XR time is zero.
                self.check(f, k, 0 if k == "xr_predicted_ns" and not headset else v,
                           base.get(k), k.endswith("_s"))
        else:
            base.update(clocks)
            key = f if audit.take else presentation if presented else None
            if key is not None:
                if key in audit.reverse:
                    raise ValueError(f"duplicate view presentation {key}")
                audit.links[f], audit.reverse[key] = key, f
                if audit.take and key in audit.images:
                    audit.match_shot(f, audit.images[key], version, base,
                                     dict(row, sim_s=row["simulation_s"], sample_s=row["time_s"]))
        if audit.image_id(f) is not None:
            self.check(f, "extent", size, self.size)
        self.clocks[f] = base
        self.samples[f] = dict(engineFrame=f, epoch=epoch, version=version, tick=natural(row["tick"]),
                               inputSeconds=clocks["input_s"], animationSeconds=clocks["animation_s"],
                               simulationSeconds=clocks["sim_s"], displaySeconds=display, predictedDisplayNs=predicted,
                               timeSeconds=number(row["time_s"]), presented=presented, size=size, eyes=eyes,
                               matrices=matrices, nearM=near, farM=far, summary=dict(
                                   viewIpdMm=distance(*eyes), viewHeadset=headset, viewFocusM=focus,
                                   viewConvergenceM=convergence, presentation=presentation))

    def actor(self, frame, row, sample):
        name = sample["actor"]
        targets = self.landmarks[frame]
        targets.append(dict(actor=name, kind="eyes", pointA=vector(row, "eyes")))
        for side in SIDES:
            landmark = dict(actor=name, side=side, kind="palm", pointA=vector(row, side+"_palm"))
            if sample.get(side+"Reach", 0) > 0:
                landmark.update(pointB=vector(row, side+"_goal"), reach=sample[side+"Reach"],
                                errorMm=sample[side+"GoalErrorMm"])
            targets.append(landmark)

    def targets(self, f):
        if self.audit.mesh:
            yield from self.audit.mesh.by_frame.get(f, {}).values()
        yield from self.landmarks.get(f, ())

    def measure(self, sample, record):
        result = {}
        for key in ("pointA", "pointB"):
            if key not in record:
                continue
            result[key] = {side: project(matrix, record[key], sample["size"])
                           for side, matrix in zip(SIDES, sample["matrices"])}
        return result

    def valid(self, f):
        return f in self.samples and f not in self.audit.unsafe_projection

    def summarize(self):
        audit = self.audit
        events = {event["engineFrame"]: event.get("mesh") for event in audit.events}
        stats = {s: Counter() for s in SIDES}
        count = both = 0
        selected = {}
        if audit.mesh:
            for item in audit.report["mesh"]["pairs"]:
                for key in ("closest", "maxCrossings"):
                    if item[key] is not None:
                        selected[id(item[key])] = item[key]
        selected.update({id(item): item for item in events.values() if item is not None})
        if audit.stage:
            for pair in audit.report["stage"]["pairs"]:
                for target in (pair["closest"],pair["maxCrossings"]):
                    if target is not None:
                        selected[id(target)] = target
            selected.update({id(e["stage"]):e["stage"] for e in audit.events if "stage" in e})
        for f in sorted(audit.frames):
            if f not in self.samples:
                audit.issue("view_gap", f, source="views")
                continue
            view = self.samples[f]
            summary = view["summary"]
            actor_camera = audit.framing.camera.get(f)
            if actor_camera:
                self.check(f, "headset", summary["viewHeadset"], actor_camera["headset"])
                if not summary["viewHeadset"]:
                    center = [sum(pair)/2 for pair in zip(*view["eyes"])]
                    if distance(actor_camera["eye"], center) > .05:
                        self.check(f, "eye", center, actor_camera["eye"])
                    for name in ("focusM", "convergenceM"):
                        key = "view" + name[0].upper() + name[1:]
                        self.check(f, name, summary[key], actor_camera[name], True)
            if not self.valid(f):
                continue
            if self.depth:
                self.depth.begin(view)
            for target in self.targets(f):
                values = self.measure(view, target)
                if self.depth:
                    self.depth.measure(values)
                if target.get("kind")=="stage":
                    audit.stage.projected(target,values)
                if "marker" in target:
                    audit.tracking.measured(view,target,values["pointA"],self.depth)
                for eyes in values.values():
                    count += 1
                    both += all(pos["status"] == "inside" for pos in eyes.values())
                    for side in SIDES:
                        stats[side][eyes[side]["status"]] += 1
                if id(target) in selected or self.depth and self.depth.planes:
                    target["raster"] = values
                if audit.image_id(f) is None or not any(
                        pos["status"] == "inside" for p in values.values() for pos in p.values()):
                    continue
                if target.get("kind")=="stage":
                    score = (-2 if target["crossings"] else 1.25,target["gapMm"],
                             -target["crossings"],-target["intersections"])
                elif target.get("kind")=="solid":
                    score = (-1 if target["gapMm"]<0 else 1.25,target["gapMm"])
                elif target.get("section"):
                    score = (0 if events.get(f) is target else 1, not target["crossings"],
                             target["gapMm"], -target["crossings"])
                elif target.get("digit"):
                    score = (.5 if target["gapMm"] < 1 else 1.5, target["gapMm"], -target["within025Mm2"])
                elif "marker" in target:
                    score = (1.75,target["marker"])
                elif target.get("reach") == 1:
                    score = (2, -target["errorMm"])
                else:
                    score = ({"palm": 3, "eyes": 4, "prop": 5}[target["kind"]],)
                if f not in self.best or score < self.best[f][0]:
                    self.best[f] = (score, target, values)
        report = dict(samples=len(self.samples), presented=sum(v["presented"] for v in self.samples.values()),
                      headset=sum(v["summary"]["viewHeadset"] for v in self.samples.values()),
                      rejected=sum(not self.valid(f) for f in self.samples), points=count,
                      insideBoth=both, perEye=stats, details=0)
        for key in ("viewIpdMm", "viewFocusM", "viewConvergenceM"):
            values = [v["summary"][key] for f, v in self.samples.items()
                      if self.valid(f) and v["summary"][key] is not None]
            if values:
                report[key] = [min(values), max(values)]
        audit.report["views"] = report
        if audit.stage:
            audit.stage.summarize_projections()
        if self.depth:
            self.depth.planes.clear()
            self.depth.paint.clear()
            report["depth"] = self.depth.report
        for f in sorted(self.best, key=lambda f: self.best[f][0])[:3]:
            self.priority.append(("projection", f, "Stereo raster detail"))
        for event in audit.events:
            f = event["engineFrame"]
            if self.valid(f):
                event.update(self.samples[f]["summary"])
        for shot in audit.dynamics.shots:
            for tap in shot["taps"]:
                f = tap["engineFrame"]
                if self.valid(f):
                    tap.update(self.samples[f]["summary"])
                    tap.setdefault("presented", self.samples[f]["presented"])

    def annotate(self, rows):
        for row in rows:
            f = row.get("engineFrame")
            if self.valid(f):
                row.update(self.samples[f]["summary"])

    def export(self, out):
        fields = ("engineFrame imageFrame epoch version tick timeSeconds inputSeconds animationSeconds "
                  "simulationSeconds displaySeconds predictedDisplayNs presentation presented viewHeadset "
                  "viewFocusM viewConvergenceM viewIpdMm nearM farM usable width height").split()
        matrix_columns = FIELDS[FIELDS.index("left_eye_x"):]
        def cameras():
            for f, v in self.samples.items():
                flat = []
                for eye, matrix in zip(v["eyes"], v["matrices"]):
                    flat.extend(eye)
                    for line in matrix:
                        flat.extend(line)
                yield dict(v, imageFrame=self.audit.image_id(f), usable=self.valid(f),
                           width=v["size"][0], height=v["size"][1], **v["summary"],
                           **dict(zip(matrix_columns, flat)))
        write_table(out, "views.csv", fields + matrix_columns, cameras())
        if not (self.audit.mesh or self.landmarks):
            return
        fields = ("engineFrame imageFrame imageKind epoch version tick timeSeconds presentation presented kind actor side "
                  "other section otherSide gapMm crossings triangleA triangleB reach errorMm point xM yM zM").split()
        if self.audit.fingers:
            fields += ["digit", "labelsCalibrated", "insideMm2", "within025Mm2", "within1Mm2", "pressurePath"]
        if self.audit.tracking.requested or self.audit.solids or self.audit.stage:
            fields += ["body"]
        if self.audit.solids or self.audit.stage:
            fields += ["bodyName"]
        if self.audit.solids:
            fields += ["shape","penetrationMm"]
        if self.audit.stage:
            fields += ["group","instance","instanceName","intersections","parentSolidGapMm"]
        if self.audit.tracking.requested:
            fields += ["marker","space","generation","radiusM"]
        fields += [s + k for s in SIDES for k in ("Status", "X", "Y", "DepthM", "NdcZ", "FocusOffsetMm")]
        fields += ["disparityPx", "verticalPx"]
        if self.depth:
            fields += [side+"Z"+k[0].upper()+k[1:] for side in SIDES for k in depth_evidence.FIELDS]
        write_table(out, "projections.csv", fields, self.projections())

    def projections(self):
        for f, sample in self.samples.items():
            if not self.valid(f):
                continue
            for record in self.targets(f):
                rays = record.get("raster") or self.measure(sample, record)
                for key, eyes in rays.items():
                    coords = dict(zip(("xM", "yM", "zM"), record[key]))
                    row = dict(record)
                    row.update(sample)
                    row.update(sample["summary"])
                    image = self.audit.image_id(f)
                    kind = "none" if image is None else (
                        "anchor" if self.audit.images[image].shutter is not None else "instant")
                    row.update(imageFrame=image, imageKind=kind, point=key[-1],
                               kind=record.get("kind", "surface"), **coords)
                    if row["kind"] == "digit":
                        row["labelsCalibrated"] = False
                    for side, eye in eyes.items():
                        row[side+"Status"] = eye["status"]
                        row[side+"DepthM"] = eye["w"]
                        if eye["w"] > 0:
                            row[side+"FocusOffsetMm"] = (eye["w"] - row["viewFocusM"]) * 1000
                        for field in ("x", "y", "z"):
                            row[side + ("NdcZ" if field == "z" else field.upper())] = eye.get(field)
                        for name, value in eye.get("depth", {}).items():
                            row[side+"Z"+name[0].upper()+name[1:]] = value
                    if all(p["status"] == "inside" for p in eyes.values()):
                        row["disparityPx"] = eyes["left"]["x"] - eyes["right"]["x"]
                        row["verticalPx"] = eyes["left"]["y"] - eyes["right"]["y"]
                    yield row

    def details(self, out, locations, pictures, stereo):
        for idx, loc in enumerate(locations):
            f = loc["engineFrame"]
            # Never put a marker on a borrowed neighbour or on an exposure
            # merely containing this tap. Only an exact anchor can get a crop.
            if not loc["exact"] or f not in self.best or self.audit.image_id(f) != loc["imageFrame"]:
                continue
            _, target, values = self.best[f]
            images = pictures(loc["imageFrame"])
            sides = SIDES if stereo else SIDES[:1]
            boxes = {}
            result = Image.new("RGB", (288 * len(sides), 288 + media.HEADER), media.BG)
            for i, side in enumerate(sides):
                positions = {key[-1]: eyes[side] for key, eyes in values.items()}
                image = images[i]
                tile, bounds = crop(image, side, positions)
                result.paste(tile, (i*288, 0))
                if bounds is not None:
                    boxes[side] = bounds
            if not boxes:
                continue
            reference = {k: target[k] for k in ("actor", "side", "section", "other", "otherSide",
                         "gapMm", "crossings", "triangleA", "triangleB", "reach", "errorMm", "digit",
                         "within025Mm2", "within1Mm2", "insideMm2", "marker","body","space","radiusM",
                         "bodyName","shape","penetrationMm","group","instance","instanceName","intersections",
                         "parentSolidGapMm") if k in target}
            name = f"raster-{idx:02d}.png"
            result.save(out / name, compress_level=2)
            loc["raster"] = dict(file=name, kind=target.get("kind", "surface"), boxes=boxes,
                                 points=values, anchorOnly="exposureIndex" in loc, **reference)
            self.audit.report["views"]["details"] += 1


def crop(image, side, positions):
    label = side[0].upper()
    inside = {k: v for k, v in positions.items() if v["status"] == "inside"}
    if image is None or not inside:
        tile = Image.new("RGB", (288, 288 + media.HEADER), media.BG)
        status = "missing" if image is None else " / ".join(p["status"] for p in positions.values())
        ImageDraw.Draw(tile).text((8, 4), f"{label}   {status}", media.ALERT, font=media.font())
        return tile, None
    # Select up to 144x144 original pixels with no perspective correction,
    # no subpixel warp and nearest-neighbour enlargement. Markers live in
    # the outer corners; retain the centre pixels for visual inspection.
    x = [p["x"] for p in inside.values()]
    y = [p["y"] for p in inside.values()]
    width = min(144, image.width, image.height)
    primary = next(iter(inside.values()))
    if max(max(x)-min(x), max(y)-min(y)) > width-14:
        x, y = [primary["x"]], [primary["y"]]
    left = min(image.width-width, max(0, math.floor((max(x)+min(x)-width)/2)))
    top = min(image.height-width, max(0, math.floor((max(y)+min(y)-width)/2)))
    bounds = [left, top, left+width, top+width]
    pixels = image.crop(bounds).resize((288, 288), Image.Resampling.NEAREST)
    draw = ImageDraw.Draw(pixels)
    marks = []
    for k, pos in inside.items():
        px = (pos["x"]-left) * 288/width
        py = (pos["y"]-top) * 288/width
        if not (0 <= px < 288 and 0 <= py < 288):
            continue
        colour = media.ACCENT if k == "A" else media.ALERT
        radius = 11 if k == "A" else 17
        for dx in (-1, 1):
            for dy in (-1, 1):
                u, v = round(px)+dx*radius, round(py)+dy*radius
                line = [(u-6*dx, v), (u, v), (u, v-6*dy)]
                draw.line(line, fill=media.BG, width=4)
                draw.line(line, fill=colour, width=2)
        marks.append(f'{k} {pos["x"]:.1f},{pos["y"]:.1f}')
    tile = Image.new("RGB", (288, 288+media.HEADER), media.BG)
    tile.paste(pixels, (0, media.HEADER))
    ImageDraw.Draw(tile).text((8, 4), label+"   "+"   ".join(marks), media.FG, font=media.font())
    return tile, bounds
