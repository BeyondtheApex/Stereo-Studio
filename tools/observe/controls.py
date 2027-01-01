"""Join recorded hand controls to exact simulation steps, render samples and exposures."""
from __future__ import annotations

from bisect import bisect_left
from collections import Counter, defaultdict
import json
import math

from motion import SIDES, approximately, distance, extreme, natural, number, write_table
from xr_timing import inspect as inspect_xr

OWNERS = ("auto", "timeline", "replay", "desktop", "controller", "unavailable")
POSE = "Owner Targeted Grip Cancelled SourceSeconds Weight X Y Z Qx Qy Qz Qw".split()
SUMMARY = [side + key for side in SIDES for key in ("Owner", "Grip", "SourceSeconds")]
XR_FIELDS = ("syncToBeginMs", "beginToSubmitMs", "syncToSubmitMs", "submitToEndMs", "syncToEndMs")


def boolean(value):
    if type(value) is not bool:
        raise ValueError("expected boolean input state")
    return value


def coords(value, count):
    if not isinstance(value, list) or len(value) != count:
        raise ValueError(f"expected {count} components")
    return [number(x) for x in value]


def pose(entry, side):
    src = entry[side]
    grip, cancelled = boolean(src["grip"]), boolean(src.get("cancelled", False))
    owner = src["owner"]
    if owner not in OWNERS or (grip and cancelled):
        raise ValueError(f"invalid {side} input owner or cancelled grip")
    weight = number(src.get("weight", 1))
    if not 0 <= weight <= 1:
        raise ValueError("weight outside [0,1]")
    stamp=number(src["timestamp"])
    if stamp < 0:
        raise ValueError("negative source input time")
    values = [owner, boolean(src["targeted"]), grip, cancelled, stamp, weight]
    values += coords(src["position"], 3)
    if "rotation" in src:
        q = coords(src["rotation"], 4)
        if not math.isclose(math.hypot(*q), 1, abs_tol=.001):
            raise ValueError("non-unit input quaternion")
        values += q
    return dict(zip([side + k for k in POSE], values))


def subset(sample, keys):
    return {key: sample[key] for key in keys if key in sample}


class Controls:
    def __init__(self, audit):
        self.audit = audit
        self.path = audit.options.input_log
        self.selected = {}
        self.fixed = {}
        self.sensors = []
        self.by_frame = defaultdict(list)
        self.priority = []
        self.report = {}
        self.latest = []
        self.had_xr_timing = False
        self.legacy = 0

    def observe(self, record, epoch):
        rendered = boolean(record["rendered"])
        self.latest = []
        for side in SIDES:
            raw = record[side]
            state = dict(side=side, epoch=epoch, sequence=natural(raw["sequence"]),
                         revision=natural(raw["revision"]), source=natural(raw["source"]),
                         rendered=rendered, gripValue=number(raw["gripValue"]), hostSync=number(raw["hostSync"]))
            for key in ("changeNs", "predictedNs"):
                value = raw[key]
                if not isinstance(value, str) or not -(1<<63) <= int(value) < (1<<63):
                    raise ValueError("expected exact decimal OpenXR timestamp")
                state[key] = value
            for key in ("tracked", "focus", "poseValid", "gripActive", "gripChanged", "armed",
                        "grip", "pressed", "released", "cancelled"):
                state[key] = boolean(raw[key])
            if state["grip"] and not (state["tracked"] and state["armed"] and state["gripActive"]):
                raise ValueError("grip while controller is inhibited")
            state.update(zip("xyz", coords(raw["position"], 3)))
            state.update(zip(("qx", "qy", "qz", "qw"), coords(raw["rotation"], 4)))
            self.sensors.append(state)
            self.latest.append(state)

    def check_metric(self, frame, name, observed):
        value = self.audit.render_clocks.get(frame, {}).get(name)
        if value is None:
            return
        matches = approximately(value, observed) if name == "input_s" else value == observed
        if not matches:
            self.audit.issue("input_mismatch", frame, field=name, expected=value, observed=observed)

    def load(self):
        audit = self.audit
        displays = [f for f, m in audit.render_clocks.items() if m["presented"]]
        display_index = 0
        pending = []
        line = 0
        previous = -1
        try:
            with self.path.open(encoding="utf-8-sig") as stream:
                for line, text in enumerate(stream, 1):
                    raw = json.loads(text)
                    if not isinstance(raw, dict):
                        raise ValueError("expected a JSON object")
                    kind, epoch = raw["kind"], natural(raw["epoch"])
                    if kind == "controller":
                        self.observe(raw, epoch)
                        continue
                    if kind not in ("fixed_input", "input", "sample_input"):
                        raise ValueError(f"unknown input record {kind}")
                    tick, seconds = natural(raw["tick"]), number(raw["transport"])
                    row = dict(epoch=epoch, tick=tick, seconds=seconds, **pose(raw, "right"))
                    if kind == "fixed_input":
                        if (epoch, tick) in self.fixed:
                            raise ValueError(f"duplicate fixed sample {epoch}/{tick}")
                        self.fixed[epoch, tick] = row
                        pending.append(row)
                        continue
                    presented = kind == "input"
                    self.legacy += int("frame" not in raw)
                    if "frame" in raw:
                        frame = natural(raw["frame"])
                    elif not presented or (audit.take and not audit.render_clocks):
                        raise ValueError("legacy trace needs --metrics or --views to recover engine frames")
                    elif audit.render_clocks:
                        if display_index >= len(displays):
                            raise ValueError("more selected inputs than metric presentations")
                        frame = displays[display_index]
                    else:
                        frame = display_index
                    if frame <= previous:
                        raise ValueError("duplicate or out-of-order selected input")
                    previous = frame
                    presentation = natural(raw.get("presentation", display_index))
                    if "presentation" in raw and presentation != display_index:
                        audit.issue("input_presentation", frame, expected=display_index, observed=presentation)
                    display_index += int(presented)
                    row.update(engineFrame=frame, presentation=presentation, presented=presented, **pose(raw, "left"))
                    self.selected[frame] = row
                    base = audit.align(frame, {"tick": tick, "time_s": seconds}, "input_log", epoch)
                    base.setdefault("presented", presented)
                    if not audit.render_clocks:
                        audit.mapping_source = "input_log"
                        if not audit.take:
                            audit.report["imageIdentity"] = "presentation"
                        image = frame if audit.take else presentation if presented else None
                        if image is not None:
                            if image in audit.reverse:
                                raise ValueError(f"duplicate input presentation {image}")
                            audit.reverse[image] = frame
                            audit.links[frame] = image
                    for field, value in (("presentation", presentation), ("presented", presented),
                                         ("input_s", row["rightSourceSeconds"]), ("grip", row["rightGrip"]),
                                         ("owner", OWNERS.index(row["rightOwner"])),
                                         ("left_owner", OWNERS.index(row["leftOwner"]))):
                        self.check_metric(frame, field, value)
                    if "inputTarget" in base:
                        delta = distance(base["inputTarget"], [row["right"+axis] for axis in "XYZ"])
                        if delta > .01:
                            audit.issue("input_mismatch",frame,delta,field="target",deltaMm=delta)
                    if "desktopEventMs" in base:
                        row["desktopEventMs"] = base["desktopEventMs"]
                    if self.latest and self.latest[0]["rendered"] and self.latest[0]["epoch"] == epoch:
                        for obs in self.latest:
                            side = obs["side"]
                            obs["engineFrame"] = frame
                            row.update({side+"Sequence": obs["sequence"], side+"Tracked": obs["tracked"],
                                        side+"GripValue": obs["gripValue"], side+"Armed": obs["armed"]})
                            self.check_metric(frame, "xr_predicted_ns", int(obs["predictedNs"]))
                        self.latest = []
                    self.had_xr_timing |= "xr" in raw
                    for fixed in pending:
                        if epoch == fixed["epoch"]:
                            fixed["engineFrame"] = frame
                    pending.clear()
            if self.had_xr_timing:
                with self.path.open(encoding="utf-8-sig") as stream:
                    result = inspect_xr(stream)
                for item in result.pop("samples"):
                    self.selected[item["frame"]].update(subset(item, XR_FIELDS))
                self.report["xr"] = result
        except (ValueError, KeyError, TypeError, AttributeError) as exc:
            raise ValueError(f"{self.path}:{line}: {exc}") from exc
        if not self.selected:
            raise ValueError(f"{self.path}: no selected input")
        self.fixed_steps()

    def fixed_steps(self):
        # A render may consume several distinct actions. Locate each step at
        # the first render reaching its tick, including offscreen evaluations.
        clocks = defaultdict(list)
        for frame, m in self.audit.render_clocks.items():
            if m["epoch"] is not None:
                clocks[m["epoch"]].append((m["tick"], frame))
        previous = {}
        for (epoch, tick), row in self.fixed.items():
            frame = row.get("engineFrame")
            sequence = clocks[epoch]
            if sequence:
                i = bisect_left(sequence, (tick, -1))
                frame = sequence[i][1] if i < len(sequence) else None
            if frame is None:
                raise ValueError(f"{self.path}: no consuming frame for fixed input {epoch}/{tick}")
            row["engineFrame"] = frame
            self.by_frame[frame].append(row)
            if epoch in previous and tick != previous[epoch] + 1:
                self.audit.issue("fixed_input_gap", frame, epoch=epoch, tick=tick, previousTick=previous[epoch])
            previous[epoch] = tick
            current = self.audit.frames.get(frame, {})
            if tick > current.get("tick", tick) or row["seconds"] > current.get("time", row["seconds"]) + 1e-5:
                self.audit.issue("fixed_input_future", frame, tick=tick, source="fixed_input")
        for frame, metric in self.audit.render_clocks.items():
            if frame not in self.selected:
                self.audit.issue("input_gap", frame, source="input_log")
            count = len(self.by_frame.get(frame, ()))
            if metric.get("simSteps", count) != count:
                self.audit.issue("fixed_input_count", frame, expected=metric["simSteps"], observed=count)

    def summarize(self):
        audit = self.audit
        budget = audit.options.xr_submit_limit_ms
        self.report.update(samples=len(self.selected), legacySamples=self.legacy,
                           fixed=len(self.fixed), deviceObservations=len(self.sensors)//2,
                           offscreen=sum(not s["presented"] for s in self.selected.values()),
                           fixedCancellations=sum(s["rightCancelled"] for s in self.fixed.values()))
        for side in SIDES:
            owners = Counter(s[side+"Owner"] for s in self.selected.values())
            changes = []
            previous = None
            for f, row in self.selected.items():
                current = (row["epoch"], row[side+"Owner"], row[side+"Grip"], row[side+"Cancelled"])
                if current != previous:
                    changes.append(dict(engineFrame=f, tick=row["tick"], seconds=row["seconds"], owner=current[1],
                                        grip=current[2], cancelled=current[3], sourceSeconds=row[side+"SourceSeconds"]))
                previous = current
            lost = [s for s in self.sensors if s["side"] == side and not s["tracked"]]
            self.report[side] = dict(owners=dict(owners), transitions=len(changes), changes=changes[:64],
                                     untracked=len(lost), suppressed=sum(s["side"] == side and s["tracked"] and
                                     s["gripActive"] and not s["armed"] and s["gripValue"] > .62 for s in self.sensors))
            for state in changes:
                if state["cancelled"]:
                    self.priority.append(("control", state["engineFrame"], side+" cancellation"))
                    break
        cost = extreme((f,r.get("syncToSubmitMs")) for f,r in self.selected.items())
        if cost:
            self.priority.insert(0, ("control", cost["engineFrame"], "XR sync to submit"))
            self.report["syncToSubmitMs"] = cost
        elif budget is not None:
            raise ValueError("--xr-submit-limit-ms needs a synchronized XR observation")
        if budget is not None:
            for f,row in self.selected.items():
                if row.get("syncToSubmitMs",0) > budget:
                    audit.issue("xr_submit_budget",f,row["syncToSubmitMs"],milliseconds=row["syncToSubmitMs"])
        self.report["xrSubmitLimitMs"] = budget
        desktop = extreme((f,r.get("desktopEventMs")) for f,r in self.selected.items())
        if desktop:
            self.report["desktopEventMs"] = desktop
            self.priority.insert(0,("control",desktop["engineFrame"],"Desktop event to submit"))
        if audit.take and not audit.render_clocks:
            for f, image in audit.images.items():
                sample = self.selected.get(f)
                if not sample:
                    continue
                timing = image.timing or {}
                if not isinstance(timing,dict):
                    raise ValueError(f"expected capture timing object at frame {f}")
                if image.version is not None and (image.version >> 40):
                    expected = (sample["epoch"] << 40) | f
                    if expected != image.version:
                        audit.issue("input_mismatch",f,field="version",expected=expected,observed=image.version)
                for key, expected, actual in (("time",sample["seconds"],image.time),
                                              ("tick",sample["tick"],timing.get("physicsTick")),
                                              ("inputSeconds",sample["rightSourceSeconds"],timing.get("inputSeconds"))):
                    if actual is None:
                        continue
                    if key=="tick":
                        matches = natural(actual)==expected
                    else:
                        matches = approximately(number(actual),expected)
                    if not matches:
                        audit.issue("input_mismatch",f,field=key,expected=expected,observed=actual)
        for shot in audit.dynamics.shots:
            for tap in shot["taps"]:
                sample = self.selected.get(tap["engineFrame"])
                if not sample:
                    audit.issue("shutter_input_gap",shot["engineFrame"],sampleEngineFrame=tap["engineFrame"])
                else:
                    if sample["tick"] != tap["tick"] or not approximately(sample["seconds"],tap["seconds"]):
                        audit.issue("shutter_input_mismatch",shot["engineFrame"],sampleEngineFrame=tap["engineFrame"])
                    tap.update(subset(sample, SUMMARY))
        for event in audit.events:
            f, tick = event["engineFrame"], event["tick"]
            sample = self.selected.get(f)
            if sample:
                event["controls"] = subset(sample, SUMMARY + ["leftCancelled","rightCancelled","syncToSubmitMs"])
                event.update(subset(sample, ["leftOwner", "rightOwner"]))
            if event["type"] not in ("grab","release"):
                continue
            epoch = event.get("epoch")
            if epoch is None and sample:
                epoch = sample["epoch"]
            fixed = self.fixed.get((epoch, tick))
            if not fixed:
                audit.issue("event_input_gap", f, eventIndex=event["index"], tick=tick)
                continue
            event["fixedInput"] = fixed
            for field in ("Owner","Grip","Cancelled","SourceSeconds"):
                event["fixed"+field] = fixed["right"+field]
            if (fixed["engineFrame"] != f or not approximately(event["transport"],fixed["seconds"])
                or event.get("owner",fixed["rightOwner"]) != fixed["rightOwner"]
                or event.get("cancelled",fixed["rightCancelled"]) != fixed["rightCancelled"]
                or (event["type"]=="grab" and not fixed["rightGrip"])):
                audit.issue("event_input_mismatch", f, eventIndex=event["index"], tick=tick)
        audit.report["controls"] = self.report

    def annotate(self, rows):
        for row in rows:
            f = row.get("engineFrame")
            sample = self.selected.get(f)
            if sample:
                row.update(subset(sample, SUMMARY))
                row["fixedSteps"] = len(self.by_frame.get(f, ()))
                if "syncToSubmitMs" in sample:
                    row["xrSyncToSubmitMs"] = sample["syncToSubmitMs"]

    def export(self, out):
        def indexed(rows):
            for row in rows:
                frame = row.get("engineFrame")
                yield dict(row, imageFrame=self.audit.image_id(frame))
        base = "engineFrame imageFrame epoch tick seconds".split()
        fields = base + ["presentation","presented"]
        fields += [side + key for side in SIDES for key in POSE]
        if "desktopEventMs" in self.report:
            fields.append("desktopEventMs")
        if self.sensors:
            fields += [s + k for s in SIDES for k in ("Sequence","Tracked","GripValue","Armed")]
            fields += XR_FIELDS
            write_table(out, "controllers.csv", ("engineFrame imageFrame epoch side sequence revision source "
                        "rendered tracked focus poseValid gripActive gripChanged gripValue armed grip pressed released "
                        "cancelled changeNs predictedNs hostSync x y z qx qy qz qw").split(), indexed(self.sensors))
        write_table(out, "inputs.csv", fields, indexed(self.selected.values()))
        if self.fixed:
            write_table(out, "fixed-inputs.csv", base + ["right"+key for key in POSE], indexed(self.fixed.values()))
