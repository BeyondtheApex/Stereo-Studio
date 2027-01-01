"""Frame-to-frame palm orientation and gaze direction, separate from gaze target accuracy."""
from __future__ import annotations

from collections import defaultdict
from html import escape
import math

from dynamics import angle, basis, cross, norm, optional_xyz
from motion import SIDES, extreme, natural, vector, write_table

LABELS = {"left":"左掌","right":"右掌","gaze":"注视方向"}
COLUMNS = ["peakPalmStepDeg","peakGazeStepDeg"]
FIELDS = ("actor epoch channel previousEngineFrame engineFrame nextEngineFrame previousImageFrame imageFrame "
          "nextImageFrame previousSeconds timeSeconds nextSeconds dt previousTick tick previousAnimationSeconds "
          "animationSeconds stepDeg angularDegS priorStepDeg nextStepDeg fingerStepDeg normalStepDeg "
          "targetDirectionStepDeg previousAttention attention attentionQualified previousReach reach "
          "previousOwner owner ownerChanged").split()


def degrees(a,b):
    if not a or not b:
        return None
    x,y = norm(a),norm(b)
    if x is None or y is None:
        return None
    return math.degrees(math.atan2(math.hypot(*cross(x,y)),sum(p*q for p,q in zip(x,y))))


def arguments(parser):
    parser.add_argument("--palm-step-deg",type=float,help="Flag a palm orientation step above this angle")
    parser.add_argument("--gaze-step-deg",type=float,help="Flag observed gaze steps, including free gaze, above this angle")
    parser.add_argument("--inspect-turn",nargs=3,action="append",metavar=("ACTOR","CHANNEL","FRAME"),
                        help="Pin an engine-frame interval for a left, right or gaze regression, repeatable")


def validate(parser,options):
    for actor,channel,frame in options.inspect_turn or ():
        try:
            natural(frame)
        except (TypeError,ValueError):
            parser.error("--inspect-turn expects a nonnegative engine frame")
        if not actor or channel not in LABELS or not options.actors:
            parser.error("--inspect-turn needs --actors and left, right or gaze")
    for key in ("palm_step_deg","gaze_step_deg"):
        limit = getattr(options,key)
        if limit is not None and not (options.actors and 0 <= limit <= 180):
            parser.error("--"+key.replace("_","-")+" requires --actors and an angle in [0,180]")


def pose(row,channel):
    if channel=="gaze":
        eyes,goal = vector(row,"eyes"),vector(row,"target")
        return (vector(row,"gaze"),tuple(g-e for e,g in zip(eyes,goal)))
    fingers = optional_xyz(row,channel+"_fingers")
    normal = vector(row,channel+"_normal")
    return basis(fingers,normal),fingers,normal


class Turns:
    def __init__(self,audit):
        self.audit = audit
        self.priority = []
        self.previous = {}
        self.records = defaultdict(list)
        self.per_frame = defaultdict(dict)

    def actor(self,f,row,sample):
        name,epoch = sample["actor"],sample["epoch"]
        audit = self.audit
        for channel in (*SIDES,"gaze"):
            key = epoch,name,channel
            direction = pose(row,channel)
            owner = None
            if name=="$lead" and channel in SIDES:
                if audit.controls:
                    owner = audit.controls.selected.get(f,{}).get(channel+"Owner")
                elif f in audit.metrics:
                    owner = audit.metrics[f].get("left_owner" if channel=="left" else "owner")
            previous = self.previous.get(key)
            self.previous[key] = (sample,direction,owner)
            if not previous:
                continue
            before,axes,old_owner = previous
            prev_frame = before["engineFrame"]
            dt = sample["timeSeconds"]-before["timeSeconds"]
            if (dt < 0 or before["tick"]>sample["tick"] or not audit.adjacent_poses(prev_frame,f)):
                continue
            entry = dict(actor=name,epoch=epoch,channel=channel,previousEngineFrame=prev_frame,engineFrame=f,
                         previousSeconds=before["timeSeconds"],timeSeconds=sample["timeSeconds"],dt=dt,
                         previousTick=before["tick"],tick=sample["tick"],
                         previousAnimationSeconds=before["animationSeconds"],animationSeconds=sample["animationSeconds"])
            gaze = channel=="gaze"
            if gaze:
                step = degrees(axes[0],direction[0])
                entry.update(previousAttention=before["attention"],attention=sample["attention"],
                             attentionQualified=before["qualified"] and sample["qualified"],
                             targetDirectionStepDeg=degrees(axes[1],direction[1]))
                limit = audit.options.gaze_step_deg
            else:
                step = angle(direction[0],axes[0]) if direction[0] and axes[0] else None
                entry.update(fingerStepDeg=degrees(axes[1],direction[1]),normalStepDeg=degrees(axes[2],direction[2]),
                             previousReach=before.get(channel+"Reach"),reach=sample.get(channel+"Reach"),
                             previousOwner=old_owner,owner=owner,ownerChanged=old_owner!=owner
                             if old_owner is not None and owner is not None else None)
                limit = audit.options.palm_step_deg
            entry.update(stepDeg=step,angularDegS=step/dt if step is not None and dt>1.e-9 else None)
            rows = self.records[key]
            if rows and rows[-1]["engineFrame"]==prev_frame:
                rows[-1].update(nextEngineFrame=f,nextSeconds=sample["timeSeconds"],nextStepDeg=step)
                entry["priorStepDeg"] = rows[-1]["stepDeg"]
            rows.append(entry)
            if step is None:
                continue
            field = "gazeStepDeg" if gaze else channel+"PalmStepDeg"
            sample[field] = step
            summary = self.per_frame[f]
            metric = COLUMNS[int(gaze)]
            summary[metric] = max(summary.get(metric,0.),step)
            if limit is not None and step > limit:
                audit.issue("gaze_step" if gaze else "palm_step",f,step,actor=name,field=channel,
                            previousEngineFrame=prev_frame,stepDeg=step,angularDegS=entry["angularDegS"],
                            attentionQualified=entry.get("attentionQualified"),ownerChanged=entry.get("ownerChanged"),
                            limit=limit)

    def summarize(self):
        audit = self.audit
        report = dict(palmLimitDeg=audit.options.palm_step_deg,gazeLimitDeg=audit.options.gaze_step_deg,channels=[])
        landmarks = []
        for (epoch,actor,channel),rows in self.records.items():
            for row in rows:
                for prefix in ("","previous","next"):
                    frame = row.get(prefix+"EngineFrame" if prefix else "engineFrame")
                    if frame is not None:
                        row[prefix+"ImageFrame" if prefix else "imageFrame"] = audit.image_id(frame)
            valid = [r for r in rows if r["stepDeg"] is not None]
            maximum = max(valid,key=lambda r:r["stepDeg"],default=None)
            summary = dict(epoch=epoch,actor=actor,channel=channel,intervals=len(rows),observed=len(valid),
                           missing=len(rows)-len(valid),peak=maximum,
                           speed=extreme((r["engineFrame"],r["angularDegS"]) for r in valid),
                           ownerChanges=sum(r.get("ownerChanged") is True for r in rows))
            if channel=="gaze":
                summary["qualified"] = sum(r["attentionQualified"] for r in valid)
            report["channels"].append(summary)
            if maximum and maximum["stepDeg"]>1.e-5:
                landmarks.append(maximum)
        for step in sorted(landmarks,key=lambda r:-r["stepDeg"]):
            self.priority.append(("turn",step["engineFrame"],
                                  f'{step["actor"]} {step["channel"]} {step["stepDeg"]:.2f} deg'))
        for option,channels in (("palm",SIDES),("gaze",("gaze",))):
            if getattr(audit.options,option+"_step_deg") is not None and not any(
                    r["observed"] and r["channel"] in channels for r in report["channels"]):
                raise ValueError("--"+option+"-step-deg needs at least one comparable orientation interval")
        audit.report["turns"] = report
        for event in audit.events:
            event.update(self.per_frame.get(event["engineFrame"],{}))
        for shot in audit.dynamics.shots:
            for tap in shot["taps"]:
                tap.update(self.per_frame.get(tap["engineFrame"],{}))

    def annotate(self,rows):
        for row in rows:
            row.update(self.per_frame.get(row.get("engineFrame"),{}))

    def export(self,out):
        write_table(out,"actor-turns.csv",FIELDS,(r for records in self.records.values() for r in records))


def section(data,table,anchor,peak,number):
    if not data or not data["channels"]:
        return ""
    rows = []
    for channel in data["channels"]:
        r = channel["peak"] or {}
        context = []
        if "attention" in r:
            context.append(f'注意力 {r["previousAttention"]:.3f} → {r["attention"]:.3f}')
        if r.get("reach") is not None:
            context.append(f'手部权重 {r["previousReach"]} → {r["reach"]}')
        if r.get("ownerChanged"):
            context.append(f'控制来源 {escape(str(r["previousOwner"]))} → {escape(str(r["owner"]))}')
        frames = " → ".join(anchor(r[k]) if k in r else "—" for k in ("previousEngineFrame","engineFrame","nextEngineFrame"))
        rows.append((escape(channel["actor"]),channel["epoch"],LABELS[channel["channel"]],
                     f'{channel["observed"]} / {channel["intervals"]}',frames,number(r.get("timeSeconds"),5),
                     number(r.get("priorStepDeg")),number(r.get("stepDeg")),number(r.get("nextStepDeg")),
                     number(r.get("angularDegS")),peak(channel["speed"])," · ".join(context) or "—"))
    return (table("掌心与注视方向的相邻采样变化",("角色","版本","通道","有效区间","峰值前后帧","时间 s",
                  "前一步 °","峰值 °","后一步 °","该步 °/s","最高 °/s","峰值上下文"),rows)
            + '<p>掌心使用指向与法向构造完整旋转。注视方向变化包含自由视线，和注视目标的误差分别统计。'
              '速度依据实际样本间隔，时间不前进时留空。表内峰值用于定位，不代表动作有错。</p>')
