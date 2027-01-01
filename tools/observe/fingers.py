"""Offline sphere proximity by heuristic skin region, independent of render code."""
from __future__ import annotations

from collections import Counter, defaultdict
from html import escape
import math
from statistics import median

from motion import SIDES, extreme, flag, label, natural, number, write_table

REGIONS = dict(palm="掌区", thumb="拇指", index="食指", middle="中指", ring="无名指", little="小指")
COLUMNS = ("frame tick epoch time_s name hand digit grabbed gap_mm crossings inside_mm2 within_025_mm2 "
           "within_1_mm2 x y z pressure_strength preload_mm pressure_path fallback vertices faces iterations").split()
AREA = ("insideMm2", "within025Mm2", "within1Mm2")
SOLVER = ("pressureStrength", "preloadMm", "pressurePath", "fallback", "vertices", "faces", "iterations")
# The native triangle integral leaves small cancellation noise in zero-area cases.
AREA_EPS = 1.e-7


class Fingers:
    columns = ["fingerGapMm", "fingerInsideMm2", "fingerWithin025Mm2", "fingerWithin1Mm2", "fingerHands"]

    def __init__(self, audit):
        self.audit = audit
        self.priority = []
        self.regions = []
        self.buckets = defaultdict(dict)
        self.expected = defaultdict(set)
        self.hands = []
        self.summaries = defaultdict(list)
        self.per_frame = {}

    def load(self):
        self.audit.load("finger_audit", COLUMNS, self.observe)

    def observe(self, frame, row):
        audit = self.audit
        epoch, actor = natural(row["epoch"]), label(row["name"])
        side, digit = row["hand"], row["digit"]
        if side not in SIDES or digit not in REGIONS:
            raise ValueError("unknown hand or skin region")
        group = self.buckets[frame, actor, side]
        if digit in group:
            raise ValueError(f"duplicate region {actor}/{side}/{digit}")
        base = audit.align(frame, row, "finger_audit", epoch)
        gap, crossings = number(row["gap_mm"]), natural(row["crossings"])
        inside, near, wide = (number(row[k]) for k in ("inside_mm2", "within_025_mm2", "within_1_mm2"))
        strength, preload = number(row["pressure_strength"]), number(row["preload_mm"])
        mode, fallback = label(row["pressure_path"]), label(row["fallback"])
        if min(inside, near, wide) < 0 or near > wide + AREA_EPS:
            raise ValueError("invalid or reversed sphere shell areas")
        if not 0 <= strength <= 1 or preload < 0 or mode not in ("idle", "sparse", "full"):
            raise ValueError("invalid pressure metadata")
        point = tuple(number(row[k]) for k in "xyz")
        sample = dict(engineFrame=frame, epoch=epoch, actor=actor, side=side, digit=digit, kind="digit",
                      tick=natural(row["tick"]), timeSeconds=number(row["time_s"]), pointA=point,
                      grabbed=flag(row["grabbed"]), gapMm=gap, crossings=crossings, insideMm2=inside,
                      within025Mm2=near, within1Mm2=wide, pressureStrength=strength, preloadMm=preload,
                      pressurePath=mode, fallback=fallback, vertices=natural(row["vertices"]),
                      faces=natural(row["faces"]), iterations=natural(row["iterations"]))
        group[digit] = sample
        self.regions.append(sample)
        self.expected[epoch].add((actor, side, digit))
        if audit.views:
            audit.views.landmarks[frame].append(sample)
        if not base.get("presented", True):
            audit.issue("finger_offscreen", frame, actor=actor, side=side)
        if audit.options.actors and actor not in audit.people.get(frame, {}):
            audit.issue("finger_actor_mismatch", frame, actor=actor)
        if ((inside > AREA_EPS or crossings) and gap > 1.e-5 or
                near > AREA_EPS and gap > .25001 or wide > AREA_EPS and gap > 1.00001):
            audit.issue("finger_area_mismatch", frame, actor=actor, side=side, field=digit,
                        gapMm=gap, insideMm2=inside, nearMm2=near, wideMm2=wide)
        if -gap > audit.options.mesh_penetration_mm:
            audit.issue("finger_penetration", frame, -gap, actor=actor, side=side, field=digit, penetrationMm=-gap)

    def combine(self, key, parts):
        f, name, side = key
        audit = self.audit
        nearest = min(parts.values(), key=lambda r:r["gapMm"])
        info = {k:nearest[k] for k in ("epoch", "tick", "timeSeconds", "actor", "side", "gapMm", "grabbed", *SOLVER)}
        info.update(engineFrame=f, imageFrame=audit.image_id(f), closestRegion=nearest["digit"], parts=len(parts),
                    allSixRegions=len(parts)==len(REGIONS),
                    crossings=sum(r["crossings"] for r in parts.values()),
                    complete=all(target in parts for who, arm, target in self.expected[nearest["epoch"]]
                                 if who == name and arm == side))
        for k in AREA:
            info[k] = math.fsum(r[k] for r in parts.values())
        for row in parts.values():
            row["complete"] = info["complete"]
        for k in ("grabbed", *SOLVER):
            if any(r[k] != info[k] for r in parts.values()):
                audit.issue("finger_hand_mismatch", f, actor=name, side=side, field=k)
        if audit.mesh:
            surface = audit.mesh.by_frame.get(f, {}).get((name, side, "prop", "", ""))
            if not surface:
                audit.issue("finger_missing_mesh", f, actor=name, side=side)
            elif info["complete"]:
                error = abs(surface["gapMm"] - info["gapMm"])
                if error > 1.e-5:
                    audit.issue("finger_mesh_mismatch", f, error, actor=name, side=side, deltaMm=error,
                                meshGapMm=surface["gapMm"], fingerGapMm=info["gapMm"])
        self.hands.append(info)
        self.summaries[f].append(info)

    def summarize(self):
        audit = self.audit
        by_hand, by_digit = defaultdict(list), defaultdict(list)
        for item in self.regions:
            item["imageFrame"] = audit.image_id(item["engineFrame"])
            by_digit[item["epoch"], item["actor"], item["side"], item["digit"]].append(item)
        for key, parts in self.buckets.items():
            self.combine(key, parts)
        for row in self.hands:
            by_hand[row["epoch"], row["actor"], row["side"]].append(row)
        frames = set(audit.frames)
        if not audit.take and self.regions:
            frames.update(audit.saved)
        for f in sorted(frames):
            clock = audit.frames.get(f)
            if clock is None:
                audit.issue("finger_gap", f, source="finger_audit")
                continue
            if not clock.get("presented", True):
                continue
            hands = self.summaries.get(f, [])
            if clock.get("propEnabled") is False:
                if hands:
                    audit.issue("finger_prop_disabled", f, source="finger_audit")
                continue
            missing = [(name, side, region) for name, side, region in self.expected.get(clock["epoch"], ())
                       if region not in self.buckets.get((f, name, side), {})]
            if missing or not hands and clock.get("propEnabled"):
                audit.issue("finger_gap", f, max(1, len(missing)), source="finger_audit", missing=sorted(missing))
            if not hands:
                continue
            # "grabbed" describes the shared prop, including on left/partner
            # rows. Never assign ownership to an individual digit from it.
            held = {h["grabbed"] for h in hands}
            if "grabbed" in clock:
                held.add(clock["grabbed"] and clock.get("bodyId", 0) == 0)
            if len(held) != 1:
                audit.issue("finger_grab_mismatch", f)
            total = dict(fingerHands=len(hands), fingerGapMm=min(h["gapMm"] for h in hands))
            for output, field in zip(self.columns[1:4], AREA):
                total[output] = math.fsum(h[field] for h in hands)
            self.per_frame[f] = total
        report = dict(labelBasis="majority skin weights, uncalibrated", labelsCalibrated=False,
                      samples=len(self.regions), frames=len(self.summaries), hands=[], regions=[],
                      penetrationLimitMm=audit.options.mesh_penetration_mm)
        def aggregate(identity, rows):
            epoch, actor, side = identity[:3]
            held = [r["within025Mm2"] for r in rows if r["grabbed"] and r["complete"]]
            entry = dict(epoch=epoch, actor=actor, side=side, samples=len(rows), heldSamples=len(held),
                         medianHeldWithin025Mm2=median(held) if held else None,
                         nearFrames=sum(r["within025Mm2"] > AREA_EPS for r in rows),
                         crossingFrames=sum(r["crossings"] > 0 for r in rows))
            for k in ("gapMm", *AREA):
                entry[k] = extreme(((r["engineFrame"], r[k]) for r in rows), k == "gapMm")
            return entry
        priorities = []
        for key, rows in by_hand.items():
            entry = aggregate(key, rows)
            entry.update(paths=Counter(r["pressurePath"] for r in rows), fallbacks=Counter(r["fallback"] for r in rows),
                         incomplete=sum(not r["complete"] for r in rows),
                         allSixFrames=sum(r["allSixRegions"] for r in rows))
            for field in ("pressureStrength", "preloadMm", "vertices", "faces", "iterations"):
                entry[field] = extreme((r["engineFrame"], r[field]) for r in rows)
            report["hands"].append(entry)
            title = f'{entry["actor"]} {entry["side"]}'
            gap = entry["gapMm"]
            priorities.append((0 if gap["value"] < 0 else 2, gap["value"], gap["engineFrame"], title + " gap"))
            area = entry["within025Mm2"]
            if area["value"] > AREA_EPS:
                priorities.append((1, -area["value"], area["engineFrame"], title + " near area"))
            fallback = next((r for r in rows if r["fallback"] != "none"), None)
            if fallback:
                priorities.append((3, 0., fallback["engineFrame"], title + " " + fallback["fallback"]))
        for key, rows in by_digit.items():
            report["regions"].append(dict(aggregate(key, rows), digit=key[3]))
        self.priority = [("finger", f, title) for _, _, f, title in sorted(priorities)]
        audit.report["fingers"] = report
        for event in audit.events:
            f = event["engineFrame"]
            if f in self.per_frame:
                event.update(self.per_frame[f], fingers=self.summaries[f])
        for shot in audit.dynamics.shots:
            for tap in shot["taps"]:
                tap.update(self.per_frame.get(tap["engineFrame"], {}))

    def annotate(self, rows):
        for row in rows:
            row.update(self.per_frame.get(row.get("engineFrame"), {}))

    def export(self, out):
        fields = ("engineFrame imageFrame epoch tick timeSeconds actor side grabbed gapMm crossings "
                  "labelBasis labelsCalibrated").split()
        labels = dict(labelBasis="majority skin weights", labelsCalibrated=False)
        write_table(out, "finger-hands.csv", [*fields, "closestRegion", "parts", "complete",
                                             "allSixRegions", *AREA, *SOLVER],
                    (dict(r, **labels) for r in self.hands))
        write_table(out, "fingers.csv", [*fields, "digit", "complete", *AREA, "xM", "yM", "zM", *SOLVER],
                    (dict(r, **labels, **dict(zip(("xM", "yM", "zM"), r["pointA"]))) for r in self.regions))


def hand(item):
    return escape(item["actor"]) + (" 左手" if item["side"] == "left" else " 右手")


def section(data, table, peak, number):
    if not data:
        return ""
    introduction = (f'<h3>手部接近球面的面积</h3><p>共 {data["samples"]} 条分区观测。'
                    '掌区和五指按蒙皮权重的多数标签启发式划分，逐指名称仍需校正。'
                    '只统计球外 0–0.25 mm 与 0–1 mm 壳层内的三角形面积，球内面积另列。'
                    '抓握为道具状态，无法据此判断哪一指在发力。下表最小值和峰值可能来自不同帧。</p>')
    def values(item):
        return [peak(item[k], 4) for k in ("gapMm", *AREA)] + [number(item["medianHeldWithin025Mm2"], 4)]
    totals = [(hand(item), item["samples"], item["allSixFrames"], item["incomplete"], *values(item),
               " · ".join(escape(k)+f" {n}" for k,n in item["paths"].items())) for item in data["hands"]]
    rows = [(hand(item), REGIONS[item["digit"]], item["nearFrames"], *values(item))
            for item in data["regions"]]
    pressure = [(hand(item), peak(item["pressureStrength"], 3), peak(item["preloadMm"], 3),
                 peak(item["vertices"], 0), peak(item["faces"], 0), peak(item["iterations"], 0),
                 " · ".join(escape(k)+f" {n}" for k,n in item["fallbacks"].items() if k != "none") or "—")
                for item in data["hands"] if item["paths"].get("idle", 0) < item["samples"]]
    fields = ("最小间隙 mm", "球内峰值 mm²", "0.25 mm 峰值 mm²", "1 mm 峰值 mm²", "抓握时 0.25 mm 中位 mm²")
    return (introduction + table("每只手", ("角色", "帧", "六区齐全", "分区缺样", *fields, "受压路径"), totals)
            + table("蒙皮分区估计", ("角色", "暂定标签", "近接帧", *fields), rows)
            + table("受压求值峰值", ("角色", "强度", "预压 mm", "顶点", "三角形", "迭代", "回退原因与次数"), pressure))
