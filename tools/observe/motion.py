"""Offline joins between physical samples, animation landmarks, events and saved images."""
from __future__ import annotations

from bisect import bisect_left
from collections import defaultdict
import csv
from itertools import combinations, product
import json
import math
from pathlib import Path

SIDES = ("left", "right")
FILES = ("actors", "palm_audit", "events", "metrics", "probes", "bodies", "joints", "input_log",
         "mesh_audit", "finger_audit", "solid_audit", "stage_audit", "views", "prop_control")


def arguments(parser):
    from turns import arguments as turn_arguments
    from targets import arguments as target_arguments
    from dynamics import arguments as diagnostics
    from framing import arguments as camera_arguments
    camera_arguments(parser)
    target_arguments(parser)
    turn_arguments(parser)
    diagnostics(parser)
    parser.add_argument("--probes", type=Path, help="Hand, ball and table surface probes CSV")
    parser.add_argument("--bodies", type=Path, help="Published rigid body poses and velocities CSV")
    parser.add_argument("--joints", type=Path, help="Fixed-step constraint reactions CSV")
    parser.add_argument("--actors", type=Path, help="ActorLog world-space landmarks CSV")
    parser.add_argument("--palm-audit", type=Path, help="PalmAudit 1 mm hand-surface CSV")
    parser.add_argument("--input-log", type=Path, help="Selected poses, fixed actions and controller observations JSONL")
    parser.add_argument("--mesh-audit", type=Path, help="MeshAudit witness points, triangle crossings and signed prop gaps")
    parser.add_argument("--finger-audit", type=Path, help="FingerAudit sphere gaps and skin-weight region areas")
    parser.add_argument("--solid-audit", type=Path, help="Native hand and forearm gaps to rigid boxes and spheres")
    parser.add_argument("--stage-audit",type=Path,help="Render mesh distances and crossings against static, body and parts groups")
    parser.add_argument("--inspect-stage",nargs=6,action="append",metavar=("ACTOR","SIDE","SECTION","GROUP","BODY","FRAME"),
                        help="Pin a rendered group witness and adjacent exposures at an engine frame, repeatable")
    parser.add_argument("--solid-penetration-mm", type=float, help="Solid penetration review limit, default 1 mm")
    parser.add_argument("--inspect-solid",nargs=5,action="append",metavar=("ACTOR","SIDE","SECTION","BODY","FRAME"),
                        help="Pin a hand or forearm versus a rigid body at an engine frame, repeatable")
    parser.add_argument("--views", type=Path, help="Raster matrices and both eye positions for each rendered sample")
    parser.add_argument("--view-depth", action="store_true", help="Compare projected landmarks against EXR anchor Z")
    parser.add_argument("--depth-tolerance-mm", type=float, help="Axial depth tolerance for --view-depth (default 1 mm)")
    parser.add_argument("--mesh-penetration-mm", type=float, default=1., help="Flag solid prop penetration above this limit")
    parser.add_argument("--xr-submit-limit-ms", type=float, help="Flag XR host sync-to-draw time above this budget")
    parser.add_argument("--events", type=Path, help="Engine event JSONL")
    parser.add_argument("--metrics", type=Path, help="Engine timing and presentation CSV")
    parser.add_argument("--slip-mm", type=float, default=5., help="Flag XZ travel from a planted sole's first position")
    parser.add_argument("--attention-min", type=float, default=.8, help="Minimum attention weight for a gaze finding")
    parser.add_argument("--gaze-deg", type=float, default=12., help="Flag attention-qualified gaze estimates above this angle")
    parser.add_argument("--frame-budget-ms", type=float, help="Optional application CPU frame budget in milliseconds")
    parser.add_argument("--motion-keys", type=int, default=12, help="Maximum event and measurement thumbnails, 1 to 48")


def validate(parser, options):
    from turns import validate as validate_turns
    from targets import validate as validate_targets
    from dynamics import validate as diagnostics
    from stage import validate as validate_stage
    from framing import validate as validate_camera
    validate_camera(parser, options)
    validate_stage(parser,options)
    validate_targets(parser, options)
    validate_turns(parser,options)
    for actor,side,section,body,frame in options.inspect_solid or ():
        try:
            natural(frame)
            if int(body)<-1:
                raise ValueError
        except (TypeError,ValueError):
            parser.error("--inspect-solid expects a body ID >= -1 and a nonnegative engine frame")
        if not (options.solid_audit and actor and side in SIDES and section in ("hand","forearm")):
            parser.error("--inspect-solid needs --solid-audit, actor, left or right, hand or forearm, body and frame")
    if options.solid_penetration_mm is not None and not (options.solid_audit and
                                                         0 <= options.solid_penetration_mm < math.inf):
        parser.error("--solid-penetration-mm needs --solid-audit and a nonnegative finite limit")
    if options.solid_audit and options.solid_penetration_mm is None:
        options.solid_penetration_mm = 1.
    diagnostics(parser,options)
    if options.view_depth and not (options.views and (options.input / "manifest.jsonl").is_file()):
        parser.error("--view-depth needs --views and a take with manifest.jsonl")
    if options.depth_tolerance_mm is not None and not (
            options.view_depth and 0 <= options.depth_tolerance_mm < math.inf):
        parser.error("--depth-tolerance-mm needs --view-depth and a nonnegative finite tolerance")
    if not 0 <= options.mesh_penetration_mm < math.inf:
        parser.error("invalid mesh penetration limit")
    if options.xr_submit_limit_ms is not None and not (options.input_log and 0 < options.xr_submit_limit_ms < math.inf):
        parser.error("--xr-submit-limit-ms requires --input-log and a positive, finite threshold")
    if not (0 < options.attention_min <= 1 and 0 <= options.gaze_deg <= 180
            and 0 <= options.slip_mm < math.inf and 1 <= options.motion_keys <= 48):
        parser.error("invalid slip, gaze, attention or motion key limit")
    if options.frame_budget_ms is not None and not (options.metrics and 0 < options.frame_budget_ms < math.inf):
        parser.error("--frame-budget-ms requires --metrics and a finite positive budget")


def number(value):
    if isinstance(value, bool):
        raise ValueError("expected a number, got a boolean")
    result = float(value)
    if not math.isfinite(result):
        raise ValueError(f"non-finite number {value}")
    return result


def natural(value):
    if isinstance(value, bool) or not isinstance(value, (str, int)):
        raise ValueError(f"invalid index {value}")
    result = int(value)
    if result < 0:
        raise ValueError(f"negative index {value}")
    return result


def flag(value):
    if value not in ("0", "1"):
        raise ValueError(f"expected a 0/1 state, got {value!r}")
    return value == "1"


def label(value):
    if not isinstance(value, str) or not value.strip():
        raise ValueError("empty name or event type")
    return value


def table(path, required):
    with path.open(encoding="utf-8-sig", newline="") as stream:
        reader = csv.DictReader(stream, strict=True)
        fields = reader.fieldnames or []
        missing = sorted(set(required) - set(fields))
        if missing or len(fields) != len(set(fields)):
            raise ValueError(f"{path}: missing {missing} or duplicate headers")
        for row in reader:
            if None in row or None in row.values():
                raise ValueError(f"{path}:{reader.line_num}: wrong number of columns")
            yield reader.line_num, row


def vector(row, key):
    return tuple(number(row[f"{key}_{axis}"]) for axis in "xyz")


def dot(a, b):
    length = math.hypot(*a) * math.hypot(*b)
    if length < 1e-12:
        return None
    return max(-1., min(1., sum(x * y for x, y in zip(a, b)) / length))


def distance(x, y):
    return 1000 * math.dist(x, y)


def approximately(a, b):
    return math.isclose(a, b, abs_tol=1e-5, rel_tol=1e-6)


def extreme(pairs, minimum=False):
    """Keep the first frame on ties. A missing estimate must not turn into a zero."""
    values = [(frame, value) for frame, value in pairs if value is not None]
    if not values:
        return None
    frame, value = (min if minimum else max)(values, key=lambda item: item[1])
    ordered = sorted(v for _, v in values)
    return {"engineFrame": frame, "value": value, "samples": len(values),
            "p95": ordered[math.ceil(len(ordered) * .95) - 1]}


def csv_value(value):
    # These logs can contain arbitrary authored names. Export them as spreadsheet text.
    if isinstance(value, str) and value.lstrip().startswith(("=", "+", "-", "@")):
        return "'" + value
    return value


def write_table(out, name, fields, rows):
    with (out / name).open("x", encoding="utf-8", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(fields)
        for row in rows:
            writer.writerow([csv_value(row.get(k)) for k in fields])


class Audit:
    """The engine frame is the join key. Image IDs can instead be presentation IDs."""

    def __init__(self, config, source, size):
        from dynamics import Dynamics
        from controls import Controls
        from mesh import Mesh
        from framing import Framing
        from projection import Views
        from fingers import Fingers
        from targets import Targets
        from turns import Turns
        from solids import Solids
        from stage import Stage
        self.options = config
        self.take = source is not None and (source.path / "manifest.jsonl").is_file()
        self.images = source.frames if source is not None else {}
        self.frames = {}
        self.metrics = {}
        self.people = defaultdict(dict)
        self.palms = defaultdict(list)
        self.events = []
        self.issues = []
        self.previous_issue = {}
        self.active = {}
        self.staff = defaultdict(list)
        self.pairs = defaultdict(list)
        self.links = {}
        self.reverse = {}
        self.mapping_source = "metrics" if config.metrics else None
        self.unsafe_projection = set()
        self.derived = []
        self.samples = []
        self.candidates = []
        self.report = {"sources": {key: str(getattr(config, key).resolve()) for key in FILES if getattr(config, key)},
                       "limits": {"slipMm": config.slip_mm, "gazeDeg": config.gaze_deg,
                                  "attentionMin": config.attention_min, "frameBudgetMs": config.frame_budget_ms,
                                  "nearSurfaceMm": 1., "overlapMm": 1.},
                       "imageIdentity": "engine" if self.take or not config.metrics else "presentation",
                       "actors": [], "pairs": [], "events": self.events, "locations": []}
        self.dynamics = Dynamics(self)
        self.layers = []
        self.mesh = None
        self.fingers = None
        self.solids = None
        self.stage = None
        self.framing = Framing(self)
        self.views = Views(self, size) if config.views else None
        self.tracking = Targets(self)
        self.turns = Turns(self) if config.actors else None
        self.controls = None
        if config.metrics:
            self.load("metrics", "frame tick time_s".split(), self.metric)
        if self.views:
            self.views.load()
        self.render_clocks = self.metrics or (self.views.clocks if self.views else {})
        if config.input_log:
            controls = Controls(self)
            self.controls = controls
            controls.load()
            self.layers.append(controls)
        if config.actors:
            fields = "frame tick epoch time_s animation_s name local_s attention".split()
            fields += [side + suffix for side in SIDES for suffix in ("_plant", "_error")]
            vectors = ["eyes", "gaze", "target"] + [s + suffix for s in SIDES for suffix in ("_sole", "_palm", "_normal")]
            fields += [f"{name}_{axis}" for name in vectors for axis in "xyz"]
            self.load("actors", fields, self.actor)
        if config.palm_audit:
            self.load("palm_audit", "frame tick time_s a a_side b b_side center_mm opposition common_mm2 gap_mm "
                      "peak_overlap_mm within_mm2 over_mm2".split(), self.palm)
        self.dynamics.load()
        if config.mesh_audit:
            self.mesh = Mesh(self)
            self.mesh.load()
            self.layers.append(self.mesh)
        if config.solid_audit:
            self.solids = Solids(self)
            self.solids.load()
            self.layers.append(self.solids)
        if config.stage_audit:
            self.stage = Stage(self)
            self.stage.load()
            self.layers.append(self.stage)
        if config.finger_audit:
            self.fingers = Fingers(self)
            self.fingers.load()
            self.layers.append(self.fingers)
        if config.actors:
            self.layers.append(self.turns)
            self.layers.append(self.framing)
        if self.views:
            self.layers.append(self.views)
        self.layers.append(self.tracking)
        self.timeline()
        if config.telemetry_only:
            self.report["imageIdentity"] = "none"
        self.summarize()
        if config.events:
            self.read_events()
        self.dynamics.summarize()
        for layer in self.layers:
            layer.summarize()
        # Reject a pin against a missing body or an unobserved interval
        # before encoding a movie or writing any derived evidence files.
        from review_clips import candidates
        self.clips = list(candidates(self)) if self.turns or self.solids or self.stage else None

    def load(self, key, fields, callback):
        path = getattr(self.options, key)
        line = 1
        previous = -1
        try:
            for line, row in table(path, fields):
                frame = natural(row["frame"])
                if frame < previous:
                    raise ValueError("rows are out of engine frame order")
                callback(frame, row)
                previous = frame
        except (KeyError, TypeError, csv.Error, ValueError) as exc:
            raise ValueError(f"{path}:{line}: {exc}") from exc
        if previous < 0 and key in ("metrics", "actors", "views", "stage_audit"):
            raise ValueError(f"{path}: no observations")

    def issue(self, kind, frame, score=1., **data):
        if self.views and kind in ("clock_mismatch", "shutter_mismatch", "camera_mismatch",
                                   "view_mismatch", "missing_metrics", "mesh_offscreen",
                                   "shutter_missing_view", "shutter_missing_metric", "finger_offscreen",
                                   "finger_mesh_mismatch", "finger_actor_mismatch", "finger_prop_disabled",
                                   "solid_offscreen","solid_actor_mismatch","solid_witness_mismatch",
                                   "stage_offscreen","stage_actor_mismatch","stage_witness_mismatch",
                                   "stage_count_mismatch","stage_prop_disabled","stage_parent_mismatch",
                                   "solid_mesh_mismatch","solid_count_mismatch","solid_prop_disabled"):
            self.unsafe_projection.add(frame)
        # Collapse adjacent samples into one interval while retaining the worst location.
        identity = (kind, self.frames.get(frame, {}).get("epoch"),
                    *(data.get(k) for k in ("actor", "side", "other", "otherSide", "source", "field", "body", "group", "eventIndex")))
        prior = self.previous_issue.get(identity)
        if prior and (prior["lastEngineFrame"] <= frame <= prior["lastEngineFrame"] + 1
                      or (kind=="stage_crossing" and prior["lastEngineFrame"]<frame
                          and self.adjacent_poses(prior["lastEngineFrame"],frame))):
            prior["lastEngineFrame"] = frame
            prior["occurrences"] = prior.get("occurrences", 1) + 1
            if score > prior["_score"]:
                prior.update(engineFrame=frame, _score=score, **data)
            return
        item = dict(kind=kind, engineFrame=frame, firstEngineFrame=frame, lastEngineFrame=frame, _score=score, **data)
        self.issues.append(item)
        self.previous_issue[identity] = item

    def align(self, frame, row, source, epoch=None):
        tick, seconds = natural(row["tick"]), number(row["time_s"])
        base = self.frames.setdefault(frame, dict(tick=tick, time=seconds, epoch=epoch))
        if self.options.metrics and source != "metrics" and frame not in self.metrics:
            self.issue("missing_metrics", frame, source=source)
        if base["epoch"] is None:
            base["epoch"] = epoch
        for field, actual in (("tick", tick), ("epoch", epoch), ("time", seconds)):
            expected = base[field]
            if actual is not None and (actual != expected if field != "time" else not approximately(actual, expected)):
                self.issue("clock_mismatch", frame, source=source, actor=row.get("name"), field=field,
                           expected=expected, observed=actual)
        return base

    def metric(self, frame, row):
        if frame in self.metrics:
            raise ValueError(f"duplicate metric frame {frame}")
        version = natural(row["version"]) if row.get("version") else None
        # Session::simulate encodes the epoch in the high bits. Keep full-width
        # integers, including epochs and predicted times beyond binary64 precision.
        epoch = (version >> 40 or None) if version is not None else None
        base = self.align(frame, row, "metrics", epoch)
        if epoch is not None and version & 0xffffffffff != frame & 0xffffffffff:
            self.issue("clock_mismatch", frame, source="metrics", field="versionFrame",
                       expected=frame & 0xffffffffff, observed=version & 0xffffffffff)
        present = flag(row.get("presented", "1"))
        image = frame if self.take else natural(row.get("presentation", frame)) if present else None
        if image is not None:
            if image in self.reverse:
                raise ValueError(f"duplicate presentation {image}")
            self.reverse[image] = frame
            self.links[frame] = image
        fields = ("frame_ms", "gpu_ms", "submit_ms", "physics_ms", "wait_ms", "input_s",
                  "display_s", "animation_s", "sim_s", "sample_s")
        base.update({k: number(row[k]) if row.get(k) else None for k in fields})
        # RenderTiming uses -1 if the hardware counter is absent. Session
        # independently uses valid=-1 when contacts were not exported.
        if base["gpu_ms"] == -1:
            base["gpu_ms"] = None
        if any(base[k] is not None and base[k] < 0 for k in fields if k.endswith("_ms")):
            raise ValueError("negative frame cost")
        valid = None if row.get("valid") in (None, "", "-1") else flag(row["valid"])
        base.update(version=version, presented=present, valid=valid)
        if self.options.input_log or self.views:
            for key in ("presentation", "xr_predicted_ns"):
                if row.get(key):
                    base[key] = int(row[key]) if key == "xr_predicted_ns" else natural(row[key])
        self.tracking.metric(frame,row,base)
        if self.views and not self.tracking.radius and row.get("prop_x") and row.get("prop_enabled") == "1":
            self.views.landmarks[frame].append(dict(kind="prop", pointA=vector(row, "prop")))
        if (self.options.finger_audit or self.options.solid_audit or self.options.stage_audit) and row.get("prop_enabled"):
            base["propEnabled"] = flag(row["prop_enabled"])
        if self.options.input_log or self.options.actors:
            for key in ("left_owner", "owner"):
                if row.get(key):
                    base[key]=natural(row[key])
        if self.options.input_log:
            if row.get("grip"):
                base["grip"]=flag(row["grip"])
            if row.get("target_x"):
                base["inputTarget"]=vector(row,"target")
            if row.get("desktop_event_to_submit_ms"):
                base["desktopEventMs"]=number(row["desktop_event_to_submit_ms"])
        if row.get("grabbed"):
            base["grabbed"]=flag(row["grabbed"])
        if row.get("body_id"):
            base["bodyId"]=natural(row["body_id"])
        if row.get("sim_steps"):
            base["simSteps"]=natural(row["sim_steps"])
        self.metrics[frame] = base
        if valid is False:
            self.issue("invalid_simulation", frame)
        if self.options.frame_budget_ms is not None:
            if base["frame_ms"] is None:
                raise ValueError("requested timing budget needs frame_ms")
            if base["frame_ms"] > self.options.frame_budget_ms:
                self.issue("frame_budget", frame, base["frame_ms"], frameMs=base["frame_ms"])
        if image in self.images and self.take:
            self.match_shot(frame, self.images[image], version, base, row)

    def match_shot(self, frame, shot, version, base, row):
        if version is not None and version != shot.version:
            self.issue("clock_mismatch", frame, source="take", field="version",
                       expected=version, observed=shot.version)
        if shot.time is not None and not approximately(base["time"], shot.time):
            self.issue("clock_mismatch", frame, source="take", field="time",
                       expected=base["time"], observed=shot.time)
        if shot.timing is not None:
            if not isinstance(shot.timing, dict):
                raise ValueError("expected capture timing object")
            fields = {"physicsTick":"tick", "inputSeconds":"input_s", "animationSeconds":"animation_s",
                      "simulationSeconds":"sim_s", "sampleSeconds":"sample_s", "displaySeconds":"display_s",
                      "predictedDisplayNs":"xr_predicted_ns"}
            for key, column in fields.items():
                if key not in shot.timing or column not in row:
                    continue
                integer = key in ("physicsTick", "predictedDisplayNs")
                parse = int if key == "predictedDisplayNs" else natural if integer else number
                actual = parse(shot.timing[key])
                expected = parse(row[column]) if row[column] else None
                if expected is None or (actual != expected if integer else not approximately(actual, expected)):
                    self.issue("clock_mismatch", frame, source="take", field=key,
                               expected=expected, observed=actual)

    def adjacent_poses(self, previous, frame):
        # ActorLog samples presentations. Exact exposure may insert hidden
        # renders in between. A missing metric is never proof of such a render.
        skipped = frame - previous - 1
        if not skipped:
            return True
        clocks = self.frames if self.mapping_source in ("input_log", "views") else self.metrics
        return skipped <= len(clocks) and all(
            i in clocks and clocks[i].get("presented") is False
            and clocks[i]["epoch"] == self.frames[frame]["epoch"]
            for i in range(previous+1, frame))

    def actor(self, frame, row):
        name = label(row["name"])
        if name in self.people[frame]:
            raise ValueError(f"duplicate actor {name!r} at frame {frame}")
        epoch = natural(row["epoch"])
        clock = self.align(frame, row, "actors", epoch)
        weight = number(row["attention"])
        if not 0 <= weight <= 1:
            raise ValueError("invalid attention weight")
        target = tuple(t - e for t, e in zip(vector(row, "target"), vector(row, "eyes")))
        direction = dot(vector(row, "gaze"), target)
        angle = math.degrees(math.acos(direction)) if weight > 0 and direction is not None else None
        strong = weight >= self.options.attention_min
        animation = number(row["animation_s"])
        if clock.get("animation_s") is not None and not approximately(animation, clock["animation_s"]):
            self.issue("clock_mismatch", frame, actor=name, source="actors", field="animation_s",
                       expected=clock["animation_s"], observed=animation)
        elif clock.get("animation_s") is None:
            clock["animation_s"] = animation
        if strong and angle is not None and angle > self.options.gaze_deg:
            self.issue("gaze_estimate", frame, angle, actor=name, degrees=angle, weight=weight)
        sample = dict(engineFrame=frame, actor=name, epoch=epoch, tick=natural(row["tick"]),
                      timeSeconds=number(row["time_s"]), animationSeconds=animation,
                      localSeconds=number(row["local_s"]), attention=weight, gazeDeg=angle, qualified=strong)
        for side in SIDES:
            sole = vector(row, side + "_sole")
            position = (sole[0], sole[2])
            planted = flag(row[side + "_plant"])
            residual = number(row[side + "_error"]) * 1000.
            if residual < 0:
                raise ValueError("negative leg target error")
            key = (name, side)
            previous = self.active.pop(key, None)
            slip, step, anchor_id = None, None, None
            if planted:
                anchor, anchor_id = position, frame
                if previous:
                    last, old_sole, first, start = previous
                    if (last["epoch"] == epoch and self.adjacent_poses(last["engineFrame"], frame)
                            and sample["tick"] >= last["tick"] and sample["timeSeconds"] >= last["timeSeconds"]):
                        anchor, anchor_id = first, start
                        step = distance(position, old_sole)
                slip = distance(position, anchor)
                self.active[key] = (sample, position, anchor, anchor_id)
                if slip > self.options.slip_mm:
                    self.issue("planted_slip", frame, slip, actor=name, side=side, slipMm=slip,
                               anchorEngineFrame=anchor_id)
            sample.update({side + "Plant": planted, side + "Anchor": anchor_id, side + "DriftMm": slip,
                           side + "StepMm": step, side + "ErrorMm": residual})
        self.people[frame][name] = (sample, {side: (vector(row, side + "_palm"), vector(row, side + "_normal"))
                                              for side in SIDES})
        self.staff[name].append(sample)
        self.derived.append(sample)
        self.framing.actor(frame,row,sample)
        self.tracking.actor(frame,row,sample)
        self.turns.actor(frame,row,sample)
        if self.views:
            self.views.actor(frame, row, sample)
        self.dynamics.actor(frame,row)

    def palm(self, frame, row):
        self.align(frame, row, "palmAudit")
        a, b = label(row["a"]), label(row["b"])
        left, right = row["a_side"], row["b_side"]
        if a == b or left not in SIDES or right not in SIDES:
            raise ValueError("invalid hand pair")
        key = (a, left, b, right)
        if any(self.pairs.get(k) and self.pairs[k][-1]["engineFrame"] == frame
               for k in (key, (b, right, a, left))):
            raise ValueError(f"duplicate pair {key} at frame {frame}")
        area, near, overlap = (natural(row[k]) for k in ("common_mm2", "within_mm2", "over_mm2"))
        gap = number(row["gap_mm"]) if row["gap_mm"] else None
        peak = number(row["peak_overlap_mm"])
        center, opposed = number(row["center_mm"]), number(row["opposition"])
        if ((gap is None) != (area == 0) or near + overlap > area or center < 0 or peak < 0
                or abs(opposed) > 1.0001 or (not area and peak)):
            raise ValueError("inconsistent palm surface measurement")
        if self.options.actors:
            people = self.people.get(frame, {})
            if a not in people or b not in people:
                self.issue("missing_actor", frame, actor=a if a not in people else b, source="palmAudit")
            else:
                pa, na = people[a][1][left]
                pb, nb = people[b][1][right]
                estimated = distance(pa, pb)
                normal = dot(na, nb)
                if abs(estimated - center) > .1 or (normal is not None and abs(-normal - opposed) > .001):
                    self.issue("palm_pose_mismatch", frame, abs(estimated - center), actor=a, side=left,
                               other=b, otherSide=right, skeletalCenterMm=estimated, centerMm=center)
        if overlap or peak > 1.0001:
            self.issue("palm_overlap", frame, peak, actor=a, side=left, other=b, otherSide=right,
                       overlapMm=peak, areaMm2=overlap)
        sample = dict(engineFrame=frame, tick=natural(row["tick"]), timeSeconds=number(row["time_s"]),
                      a=a, aSide=left, b=b, bSide=right, centerMm=center, opposition=opposed,
                      commonMm2=area, gapMm=gap, peakOverlapMm=peak, withinMm2=near, overMm2=overlap)
        self.pairs[key].append(sample)
        self.palms[frame].append(sample)
        self.samples.append(sample)

    def timeline(self):
        if not self.mapping_source:
            self.links = {i: i for i in self.images}
            self.reverse = self.links.copy()
        self.saved = sorted(i for i, photo in self.links.items() if photo in self.images)
        for photo in self.images:
            if photo not in self.reverse:
                self.issue("unmapped_image", photo, source=self.mapping_source)
        cast = defaultdict(set)
        for name, samples in self.staff.items():
            for sample in samples:
                cast[sample["epoch"]].add(name)
        previous = None
        last_display = None
        for frame, clock in sorted(self.frames.items()):
            people = self.people.get(frame, {})
            if self.options.probes and frame not in self.dynamics.probes and clock.get("presented", True):
                self.issue("probe_gap", frame, source="probes")
            if self.options.actors and not people and clock.get("presented", True):
                self.issue("actor_gap", frame, source="actors")
            elif people:
                for name in sorted(cast[clock["epoch"]] - people.keys()):
                    self.issue("missing_actor", frame, actor=name, source="actors")
            if previous is not None:
                prior = self.frames[previous]
                same = prior["epoch"] == clock["epoch"]
                if not same:
                    last_display = None
                if same and frame != previous + 1 and (self.metrics or self.views or self.options.actors):
                    self.issue("telemetry_gap", frame, previousEngineFrame=previous)
                if same:
                    for key in ("time", "tick", "sim_s"):
                        old, new = prior.get(key), clock.get(key)
                        if old is not None and new is not None and new < old:
                            self.issue("clock_reversal", frame, old - new, field=key, previous=old, observed=new)
            if clock.get("display_s") is not None:
                current = clock["display_s"]
                if last_display is not None and current < last_display:
                    self.issue("clock_reversal", frame, last_display-current, field="display_s",
                               previous=last_display, observed=current)
                last_display = current
            previous = frame
            # Palm centers can be compared even when a surface projection was not requested.
            # Their distance alone is never treated as contact or as penetration.
            for a, b in combinations(people, 2):
                for sa, sb in product(SIDES, repeat=2):
                    d = distance(people[a][1][sa][0], people[b][1][sb][0])
                    for who, side, partner, other in ((a, sa, b, sb), (b, sb, a, sa)):
                        item = people[who][0]
                        if d < item.get("nearestCenterMm", math.inf):
                            item.update(nearestCenterMm=d, nearestSide=side, partner=partner, partnerSide=other)
            for observation in self.palms.get(frame, []):
                gap = observation["gapMm"]
                if gap is not None:
                    for name in (observation["a"], observation["b"]):
                        if name in people:
                            actor = people[name][0]
                            actor["minGapMm"] = min(gap, actor.get("minGapMm", math.inf))
        for item in self.derived + self.samples:
            item["imageFrame"] = self.image_id(item["engineFrame"])

    def image_id(self, frame):
        key = self.links.get(frame)
        return key if key in self.images else None

    def summarize(self):
        def peak(samples, key, minimum=False):
            return extreme(((row["engineFrame"], row.get(key)) for row in samples), minimum)
        def mark(kind, item, description):
            if item:
                self.candidates.append((kind, item["engineFrame"], description))
        for name, rows in self.staff.items():
            qualified = [r for r in rows if r["qualified"]]
            highest = peak(qualified, "gazeDeg")
            record = dict(name=name, samples=len(rows), attentionSamples=sum(r["attention"] > 0 for r in rows),
                          qualified=len(qualified), unavailable=sum(r["gazeDeg"] is None for r in qualified),
                          gazePeakDeg=highest, closestCenterMm=peak(rows, "nearestCenterMm", True),
                          minGapMm=peak(rows, "minGapMm", True))
            mark("gaze", highest, name)
            if not self.options.palm_audit:
                mark("center", record["closestCenterMm"], name)
            for side in SIDES:
                held = [r for r in rows if r[side + "Plant"]]
                drift = peak(held, side + "DriftMm")
                record[side] = dict(samples=len(held), spans=sum(r["engineFrame"] == r[side + "Anchor"] for r in held),
                                    driftMm=drift, stepMm=peak(held, side + "StepMm"),
                                    targetErrorMm=peak(held, side + "ErrorMm"))
                mark("sole", drift, f"{name} {side}")
            self.report["actors"].append(record)
        for (a, left, b, right), samples in self.pairs.items():
            measured = [s for s in samples if s["gapMm"] is not None]
            closest = peak(measured, "gapMm", True)
            overlap = peak(measured, "peakOverlapMm")
            label_pair = f"{a} {left} • {b} {right}"
            mark("surface" if closest else "center", closest or peak(samples, "centerMm", True), label_pair)
            if overlap and overlap["value"] > 0:
                mark("overlap", overlap, label_pair)
            self.report["pairs"].append(dict(
                a=a, aSide=left, b=b, bSide=right, samples=len(samples), projected=len(measured),
                nearFrames=sum(s["withinMm2"] > 0 for s in samples),
                overlappingFrames=sum(s["overMm2"] > 0 for s in samples),
                minCenterMm=peak(samples, "centerMm", True), minGapMm=closest,
                closest=next((s for s in measured if s["engineFrame"] == closest["engineFrame"]), None),
                maxOverlapMm=overlap, maxOverlapAreaMm2=peak(measured, "overMm2"),
                maxNearAreaMm2=peak(measured, "withinMm2")))
        metrics = self.metrics
        clocks = {key: extreme((i, sample.get(key)) for i, sample in metrics.items())
                  for key in ("frame_ms", "gpu_ms", "wait_ms", "physics_ms", "submit_ms")}
        self.report["timing"] = dict(metrics=len(metrics), saved=len(self.saved),
                                     presented=sum(m["presented"] for m in metrics.values()),
                                     validityUnknown=sum(m["valid"] is None for m in metrics.values()),
                                     invalid=sum(m["valid"] is False for m in metrics.values()),
                                     gpuUnmeasured=sum(m["gpu_ms"] is None for m in metrics.values()), **clocks)
        mark("cost", clocks["frame_ms"], "frame_ms")

    def read_events(self):
        path = self.options.events
        with path.open(encoding="utf-8-sig") as lines:
            for index, text in enumerate(lines):
                try:
                    event = json.loads(text)
                    if not isinstance(event, dict):
                        raise ValueError("expected a JSON object")
                    kind = label(event["type"])
                    frame, tick = natural(event["frame"]), natural(event["tick"])
                    transport = number(event["transport"])
                    epoch = natural(event["epoch"]) if "epoch" in event else None
                    name = label(event["name"]) if "name" in event else kind
                    for key in ("owner", "hand"):
                        if key in event:
                            label(event[key])
                    if "cancelled" in event and type(event["cancelled"]) is not bool:
                        raise ValueError("cancelled must be true or false")
                    if "value" in event:
                        number(event["value"])
                except (KeyError, TypeError, ValueError) as exc:
                    raise ValueError(f"{path}:{index+1}: {exc}") from exc
                sample = self.frames.get(frame)
                entry = dict(index=index, type=kind, name=name, engineFrame=frame, tick=tick,
                             epoch=epoch, transport=transport, imageFrame=self.image_id(frame))
                if self.events and frame < self.events[-1]["engineFrame"]:
                    self.issue("event_order", frame, eventIndex=index)
                for key in ("owner", "hand", "cancelled", "value"):
                    if key in event:
                        entry[key] = event[key]
                if sample is None:
                    if self.options.metrics or self.options.actors or self.views:
                        self.issue("event_frame_missing", frame, eventIndex=index)
                else:
                    lag = 1000 * (sample["time"] - transport)
                    delta = sample["tick"] - tick
                    entry.update(lagMs=lag, tickLag=delta, frameSeconds=sample["time"])
                    if epoch is not None and sample["epoch"] is not None and epoch != sample["epoch"]:
                        self.issue("event_epoch", frame, eventIndex=index, expected=sample["epoch"], observed=epoch)
                    if (lag < 0 and not approximately(transport, sample["time"])) or delta < 0:
                        self.issue("event_future", frame, eventIndex=index, lagMs=lag, tickLag=delta)
                    prior = self.frames.get(frame - 1)
                    if (kind == "marker" and prior and prior["epoch"] == sample["epoch"]
                            and transport < prior["time"] and not approximately(transport, prior["time"])
                            and tick <= prior["tick"]):
                        self.issue("event_late", frame, eventIndex=index, lagMs=lag, tickLag=delta)
                entry["actors"] = [actor for actor, _ in self.people.get(frame, {}).values()]
                entry["palms"] = self.palms.get(frame, [])
                entry["maxDriftMm"] = max((a[s+"DriftMm"] for a in entry["actors"] for s in SIDES
                                           if a[s+"DriftMm"] is not None), default=None)
                entry["maxQualifiedGazeDeg"] = max((a["gazeDeg"] for a in entry["actors"]
                                                    if a["qualified"] and a["gazeDeg"] is not None), default=None)
                surfaces = [p for p in entry["palms"] if p["gapMm"] is not None]
                entry["minGapMm"] = min((p["gapMm"] for p in surfaces), default=None)
                entry["maxOverlapMm"] = max((p["peakOverlapMm"] for p in surfaces), default=None)
                self.events.append(entry)

    def locate(self, frame):
        photo = self.image_id(frame)
        if photo is not None:
            return photo, True
        contributions = self.dynamics.links.get(frame)
        if contributions:
            return max(contributions, key=lambda item:item["weight"])["anchor"], False
        # Never extrapolate to an unrelated endpoint. If a sequence is sparse,
        # label the nearest saved frame as context, not as the missing sample.
        if not self.saved or not self.saved[0] <= frame <= self.saved[-1]:
            return None, False
        right = bisect_left(self.saved, frame)
        nearest = min(self.saved[max(0, right-1):right+1], key=lambda i: abs(frame - i))
        if self.frames.get(nearest, {}).get("epoch") != self.frames.get(frame, {}).get("epoch"):
            return None, False
        return self.links[nearest], False

    def finish(self, rows, findings, pictures, size, stereo):
        from motion_report import thumbnails
        import review_clips
        out = self.options.out
        lookup = {} if self.options.telemetry_only else {r["frame"]: r["movieIndex"] for r in rows}
        for image in (() if self.options.telemetry_only else rows):
            engine = self.reverse.get(image["frame"])
            if engine is not None:
                image["engineFrame"] = engine
                if engine in self.frames:
                    clock = self.frames[engine]
                    image["engineSeconds"] = clock["time"]
                    image["physicsTick"] = clock["tick"]
        self.dynamics.annotate(rows)
        for layer in self.layers:
            layer.annotate(rows)
        locations = []
        worst = {}
        for issue in self.issues:
            frame = issue["engineFrame"]
            kind = issue["kind"]
            if kind not in worst or issue["_score"] > worst[kind][0]:
                worst[kind] = issue["_score"], frame
            image = frame if issue["kind"] == "unmapped_image" else self.image_id(frame)
            issue["frame"] = image if image is not None else frame
            if image is None:
                issue["noImage"] = True
            del issue["_score"]
            findings.append(issue)
        locations.extend(("finding", frame, kind) for kind, (_, frame) in worst.items())
        for layer in self.layers:
            locations.extend(layer.priority[:3])
        locations.extend(self.dynamics.priority[:5])
        for event in self.events:
            event["movieIndex"] = lookup.get(event["imageFrame"])
            frame = event["engineFrame"]
            # Two events sharing one render can be separated by several fixed
            # steps. Force limits belong to the actual tick, not its image.
            event["findings"] = sorted(set(event["fixedFindings"]) | {i["kind"] for i in self.issues
                                        if i["kind"] not in ("joint_force","joint_torque")
                                        and i["firstEngineFrame"] <= frame <= i["lastEngineFrame"]
                                        and i.get("eventIndex", event["index"]) == event["index"]})
        locations += [("event", e["engineFrame"], e["name"]) for e in self.events]
        locations.extend(self.dynamics.priority[5:])
        for layer in self.layers:
            locations.extend(layer.priority[3:])
        order = ("overlap", "surface", "center", "gaze", "sole", "cost")
        locations.extend(sorted(self.candidates, key=lambda c: order.index(c[0])))
        grouped = {}
        for kind, frame, title in locations:
            photo, exact = self.locate(frame)
            if photo is None:
                continue
            item = grouped.setdefault(frame, dict(engineFrame=frame, imageFrame=photo, exact=exact,
                                                  movieIndex=lookup[photo], labels=[]))
            if self.images[photo].shutter is not None:
                item["exposureIndex"] = self.images[photo].shutter["exposureIndex"]
                contribution = next((x for x in self.dynamics.links.get(frame,[]) if x["anchor"] == photo),None)
                if contribution:
                    item["tapWeight"]=contribution["weight"]
            item["labels"].append(dict(kind=kind, title=title))
        if not self.options.telemetry_only:
            self.report["locations"] = thumbnails(out, list(grouped.values())[:self.options.motion_keys],
                                                  rows, pictures, size, stereo)
        if self.views:
            self.views.details(out, self.report["locations"], pictures, stereo)
        review_clips.export(self,out,pictures,stereo)
        if self.options.actors:
            fields = "engineFrame imageFrame tick actor epoch timeSeconds animationSeconds localSeconds attention gazeDeg qualified".split()
            fields += [s + k for s in SIDES for k in ("Plant", "Anchor", "DriftMm", "StepMm", "ErrorMm")]
            fields += "nearestSide partner partnerSide nearestCenterMm minGapMm".split()
            if self.framing.targets:
                fields += "leftReach leftGoalErrorMm rightReach rightGoalErrorMm".split()
            if self.framing.camera:
                fields += "eyeDepthM eyeAngleDeg focusOffsetMm convergenceOffsetMm".split()
            fields += "leftPalmStepDeg rightPalmStepDeg gazeStepDeg".split()
            write_table(out, "actors.csv", fields, self.derived)
        if self.options.palm_audit:
            fields = ("engineFrame imageFrame tick timeSeconds a aSide b bSide centerMm opposition commonMm2 gapMm "
                      "peakOverlapMm withinMm2 overMm2").split()
            write_table(out, "palms.csv", fields, self.samples)
        if self.options.events:
            fields = ("index engineFrame imageFrame movieIndex epoch tick transport type name owner hand cancelled "
                      "frameSeconds lagMs tickLag maxDriftMm maxQualifiedGazeDeg minGapMm maxOverlapMm "
                      "peakDeltaVMps gripGapMm exactForceN").split()
            if self.options.input_log:
                fields += "leftOwner rightOwner fixedOwner fixedGrip fixedCancelled fixedSourceSeconds".split()
            if self.options.mesh_audit:
                fields += "meshGapMm meshCrossings meshPropPenetrationMm".split()
            if self.fingers:
                fields += self.fingers.columns
            if self.framing.targets:
                fields.append("reachErrorMm")
            fields += self.tracking.columns()
            if self.turns:
                fields += ["peakPalmStepDeg","peakGazeStepDeg"]
            if self.solids:
                fields += "solidMinGapMm solidPenetrationMm solidCrossings solidIntersections".split()
            if self.stage:
                fields += self.stage.columns
            write_table(out, "events.csv", fields, self.events)
        self.dynamics.export(out)
        for layer in self.layers:
            layer.export(out)
        return self.report
