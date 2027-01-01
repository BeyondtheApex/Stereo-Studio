"""Offline world/body-space targets, exposure framing and optional host-read counters."""
from __future__ import annotations

from collections import Counter, defaultdict
import math
from pathlib import Path

from dynamics import cross
from motion import SIDES, distance, extreme, flag, natural, number, vector, write_table
import sphere_projection

COUNTERS = {"target_pose_reads":"targetPoseReads", "target_host_bytes":"targetHostBytes"}
FIELDS = ("engineFrame imageFrame presented presentation epoch generation tick timeSeconds animationSeconds "
          "physicalSeconds marker body space offsetX offsetY offsetZ xM yM zM radiusM usable").split()
EYE = ("status center x y depthM marginPx edge minX minY maxX maxY clip areaPx coverage frameFraction "
       "focusOffsetMm gapToFocusMm beyondFocus convergenceOffsetMm "
       "samples stepPx padMm supported foreground farther invalid edgeSamples "
       "supportedFraction foregroundFraction changedRGB changedFraction foregroundWithRGB frameChangedRGB").split()
COMPARE = ("attention attentionTargetMm leftPalmMm leftReach leftGoalMm rightPalmMm rightReach rightGoalMm").split()
SUMMARY = ("trackedTargets targetsBothInside targetsBothInView targetsBeyondFocus").split()


def arguments(parser):
    for option, space in (("--body-point","body"),("--body-point-world","world")):
        parser.add_argument(option, nargs=4, action="append", metavar=("BODY","X","Y","Z"),
                            help=f"Track a --bodies point plus a {space}-axis offset in metres, repeatable")
    parser.add_argument("--prop-radius-m", type=float, help="Project the built-in ball using --metrics and --views")
    parser.add_argument("--prop-control", type=Path,
                        help="Optional instant take changing only sphere paint, with identical Z in both runs")
    parser.add_argument("--focus-tolerance-mm", type=float,
                        help="Tag in-frame targets beyond this axial focus tolerance, in mm")


def validate(parser, options):
    markers = (options.body_point or []) + (options.body_point_world or [])
    if markers:
        if not options.bodies:
            parser.error("body points require --bodies")
        try:
            for body, *offset in markers:
                if natural(body) >= 1 << 32 or any(abs(number(x)) > 1.e8 for x in offset):
                    raise ValueError("out of range")
        except (TypeError,ValueError) as exc:
            parser.error(f"invalid body point: {exc}")
    radius = options.prop_radius_m
    if radius is not None and not (options.metrics and options.views and 0 < radius <= 1.e8):
        parser.error("--prop-radius-m requires --metrics, --views and a positive radius in metres")
    if options.prop_control is not None and not (radius and options.view_depth
            and options.prop_control.resolve()!=options.input.resolve()
            and (options.prop_control/"manifest.jsonl").is_file()):
        parser.error("--prop-control needs --prop-radius-m, --view-depth and a distinct camera take")
    limit = options.focus_tolerance_mm
    if limit is not None and not (options.views and (markers or radius is not None) and 0 <= limit < math.inf):
        parser.error("--focus-tolerance-mm requires a tracked target, --views and a finite nonnegative tolerance")


def rotate(q,offset):
    t = cross(q,offset)
    v = cross(q,tuple(a+q[3]*b for a,b in zip(t,offset)))
    return tuple(x+2*y for x,y in zip(offset,v))


def peak(samples,key,minimum=False):
    return extreme(((r["engineFrame"],r.get(key)) for r in samples), minimum)


def field(side,key):
    return side + key[0].upper() + key[1:]


def geometry(matrix, point, view, eye, z, tolerance, focus_limit,paint=None):
    width,height = view["size"]
    location = point["pointA"]
    radius = point["radiusM"]
    result = dict(center=eye["status"],status=eye["status"],depthM=eye["w"])
    if "x" in eye:
        x,y = eye["x"],eye["y"]
        result.update(x=x,y=y)
        offsets = dict(left=x,top=y,right=width-x,bottom=height-y)
        result.update(marginPx=min(offsets.values()),edge=min(offsets,key=offsets.get),
                      coverage=float(eye["status"]=="inside"))
    elif not radius:
        result["coverage"] = 0.
    if radius:
        # The centre can be outside while the surface is still in the shot.
        # A clipped sphere has no planar margin unless the full ellipse exists.
        for key in ("coverage","marginPx","edge"):
            result.pop(key,None)
        projection = sphere_projection.extent(matrix,location,view["size"],view["nearM"],view["farM"],radius)
        result.update(projection)
        if paint is not None:
            result["frameChangedRGB"] = int(paint.sum())
        samples = sphere_projection.support(matrix,location,radius,projection,z,tolerance,paint)
        if samples:
            samples["edgeSamples"] = samples.pop("edge")
            result.update(samples)
    if eye["w"] > 0:
        offset = 1000*(eye["w"]-view["summary"]["viewFocusM"])
        gap = max(0.,abs(offset)-1000*radius)
        result.update(focusOffsetMm=offset,gapToFocusMm=gap)
        convergence = view["summary"]["viewConvergenceM"]
        if convergence is not None:
            result["convergenceOffsetMm"] = 1000*(eye["w"]-convergence)
        if focus_limit is not None and result["status"] in ("inside","partial"):
            result["beyondFocus"] = gap > focus_limit
    return result


class Targets:
    def __init__(self,audit):
        self.audit = audit
        self.options = config = audit.options
        self.radius = config.prop_radius_m
        self.by_body = defaultdict(list)
        count = 0
        for space, points in (("body",config.body_point),("world",config.body_point_world)):
            for body,*xyz in points or ():
                count += 1
                self.by_body[natural(body)].append((count,space,tuple(map(number,xyz))))
        self.requested = bool(self.by_body or self.radius)
        self.priority = []
        self.counters = defaultdict(dict)
        self.people = defaultdict(dict)
        self.rows = defaultdict(list)
        self.observed = defaultdict(set)
        self.associations = []
        self.per_frame = {}
        self.spans = []

    def add(self,f,epoch,generation,tick,physical,body,marker,space,offset,p,radius):
        kind = "prop" if radius else "body"
        item = dict(kind=kind,engineFrame=f,epoch=epoch,generation=generation,tick=tick,
                    physicalSeconds=physical,body=body,marker=marker,space=space,offsetX=offset[0],
                    offsetY=offset[1],offsetZ=offset[2],pointA=p,xM=p[0],yM=p[1],zM=p[2],radiusM=radius)
        self.rows[marker,epoch,generation].append(item)
        if self.audit.views:
            self.audit.views.landmarks[f].append(item)

    def metric(self,f,row,clock):
        for source,key in COUNTERS.items():
            if row.get(source):
                self.counters[f][key] = natural(row[source])
        if self.radius and flag(row["prop_enabled"]):
            self.add(f,clock["epoch"],None,clock["tick"],clock["sim_s"],0,0,"world",(0,0,0),
                     vector(row,"prop"),self.radius)

    def body(self,f,item,p,quat,valid):
        body = item["body"]
        if body not in self.by_body:
            return
        self.observed[body].add(f)
        if not valid:
            return
        for marker,space,offset in self.by_body[body]:
            v = rotate(quat,offset) if space=="body" else offset
            position = tuple(x+y for x,y in zip(p,v))
            self.add(f,item["epoch"],item["generation"],item["tick"],item["seconds"],body,
                     marker,space,offset,position,0.)

    def actor(self,f,row,sample):
        if not self.requested:
            return
        values = dict(attention=sample["attention"],target=vector(row,"target"))
        for side in SIDES:
            key = side+"Reach"
            if key in sample:
                values[key] = sample[key]
                if sample[key] > 0:
                    values[side+"Goal"] = vector(row,side+"_goal")
        self.people[f][sample["actor"]] = values

    def measured(self,view,item,points,depth):
        for index,side in enumerate(SIDES):
            data = geometry(view["matrices"][index],item,view,points[side],
                            depth.planes.get(side) if depth else None,depth.limit if depth else None,
                            self.options.focus_tolerance_mm,depth.paint.get(side) if depth else None)
            item.update({field(side,k):v for k,v in data.items()})

    def actors(self,item):
        f = item["engineFrame"]
        target = item["pointA"]
        for name,values in self.people.get(f,{}).items():
            data = dict(actor=name,attention=values["attention"],attentionTargetMm=distance(target,values["target"]))
            for side in SIDES:
                data[side+"PalmMm"] = distance(target,self.audit.people[f][name][1][side][0])
                if side+"Reach" in values:
                    data[side+"Reach"] = values[side+"Reach"]
                if side+"Goal" in values:
                    data[side+"GoalMm"] = distance(target,values[side+"Goal"])
            self.associations.append(dict(data,**{k:item[k] for k in FIELDS}))

    def eye_summary(self,samples,side,identity):
        data = []
        for row in samples:
            if field(side,"status") not in row:
                continue
            point = {k:row.get(field(side,k)) for k in EYE}
            point.update(engineFrame=row["engineFrame"],presented=row["presented"])
            data.append(point)
        current = state = None
        for p in data:
            f = p["engineFrame"]
            same = (p["status"],p["beyondFocus"])
            if current is None or f != current["last"]+1 or state != same:
                current = dict(identity,side=side,first=f,last=f,status=p["status"],
                               beyondFocus=p["beyondFocus"],presented=0)
                state = same
                self.spans.append(current)
            current["last"] = f
            current["presented"] += int(p["presented"])
        def stats(records):
            coverage = [p["coverage"] for p in records if p["coverage"] is not None]
            return dict(samples=len(records),status=Counter(r["status"] for r in records),
                        meanCoverage=math.fsum(coverage)/len(coverage) if coverage else None,
                        inView=sum(p["status"] in ("inside","partial") for p in records),
                        beyondFocus=sum(p["beyondFocus"] is True for p in records))
        on_screen = [p for p in data if p["status"] in ("inside","partial")]
        coincident = [p["foregroundWithRGB"] for p in data if p["foregroundWithRGB"] is not None]
        result = dict(stats(data),presented=stats([p for p in data if p["presented"]]),
                      minMargin=peak(data,"marginPx",True),peakFocusGap=peak(on_screen,"gapToFocusMm"),
                      minSupport=peak(data,"supportedFraction",True),maxForeground=peak(data,"foregroundFraction"),
                      minChanged=peak(data,"changedFraction",True),
                      foregroundWithRGB=sum(coincident) if coincident else None)
        return result

    def summarize(self):
        audit = self.audit
        for key in COUNTERS.values():
            costs = [(i,c[key]) for i,c in self.counters.items() if key in c]
            if costs:
                peak_cost = extreme(costs)
                audit.report["timing"][key] = dict(total=sum(v for _,v in costs),observed=len(costs),peak=peak_cost,
                                                nonzero=sum(v>0 for _,v in costs))
        for event in audit.events:
            event.update(self.counters.get(event["engineFrame"],{}))
        for shot in audit.dynamics.shots:
            for tap in shot["taps"]:
                tap.update(self.counters.get(tap["engineFrame"],{}))
        if not self.requested:
            return
        if self.radius and not any(marker==0 for marker,_,_ in self.rows):
            raise ValueError("--prop-radius-m needs at least one frame with prop_enabled=1")
        for body in self.by_body:
            if not self.observed[body]:
                raise ValueError(f"body {body} is absent from --bodies")
            for f in sorted((audit.render_clocks.keys() | audit.dynamics.body_frames.keys())-self.observed[body]):
                audit.issue("body_point_gap",f,source="bodies",field=str(body),body=body)
        report = dict(points=[],spans=self.spans,focusToleranceMm=self.options.focus_tolerance_mm)
        per_frame = defaultdict(list)
        for (marker,epoch,generation),samples in self.rows.items():
            for item in samples:
                f = item["engineFrame"]
                clock = audit.frames.get(f,{})
                usable = (f not in audit.unsafe_projection and
                          (not audit.views or field("left","status") in item))
                item.update(imageFrame=audit.image_id(f),presentation=clock.get("presentation"),
                            presented=clock.get("presented"),timeSeconds=clock.get("time"),
                            animationSeconds=clock.get("animation_s"),usable=usable)
                if usable:
                    self.actors(item)
                    per_frame[f].append(item)
            identity = dict(marker=marker,epoch=epoch,generation=generation)
            spec = samples[0]
            usable = [s for s in samples if s["usable"]]
            summary = dict(identity,body=spec["body"],space=spec["space"],radiusM=spec["radiusM"],
                           offset=[spec["offset"+k] for k in "XYZ"],samples=len(samples),usable=len(usable))
            if audit.views:
                for side in SIDES:
                    summary[side] = self.eye_summary(usable,side,identity)
                def both(s):
                    return all(s[field(side,"status")] in ("inside","partial") for side in SIDES)
                summary.update(bothInView=sum(both(s) for s in usable),bothInside=sum(
                    all(s[field(side,"status")]=="inside" for side in SIDES) for s in usable))
            relevant = [s for s in self.associations if s["marker"]==marker and s["epoch"]==epoch
                        and s["generation"]==generation]
            summary["actors"] = []
            for name in sorted({s["actor"] for s in relevant}):
                people = [s for s in relevant if s["actor"]==name]
                actor = dict(name=name,samples=len(people),minAttentionTarget=peak(
                    [s for s in people if s["attention"]>0],"attentionTargetMm",True))
                for side in SIDES:
                    actor[side+"Palm"] = peak(people,side+"PalmMm",True)
                    actor[side+"Goal"] = peak([s for s in people if s.get(side+"Reach")==1],side+"GoalMm",True)
                summary["actors"].append(actor)
            report["points"].append(summary)
        for f,samples in per_frame.items():
            stats = dict(trackedTargets=len(samples))
            if audit.views:
                stats.update(targetsBothInside=sum(all(s[side+"Status"]=="inside" for side in SIDES) for s in samples),
                             targetsBothInView=sum(all(s[side+"Status"] in ("inside","partial") for side in SIDES)
                                                   for s in samples))
                if self.options.focus_tolerance_mm is not None:
                    stats["targetsBeyondFocus"] = sum(any(s.get(side+"BeyondFocus") for side in SIDES) for s in samples)
            self.per_frame[f] = stats
        for e in audit.events:
            e.update(self.per_frame.get(e["engineFrame"],{}))
        for shot in audit.dynamics.shots:
            for tap in shot["taps"]:
                tap.update(self.per_frame.get(tap["engineFrame"],{}))
        for span in self.spans:
            if span["status"]=="partial" or span["beyondFocus"]:
                self.priority.append(("target",span["first"],"Framing limit" if span["status"]=="partial" else "Focus offset"))
        for point in report["points"]:
            for side in SIDES:
                for k,label in (("maxForeground","Foreground Z"),("peakFocusGap","Axial focus")):
                    p = point.get(side,{}).get(k)
                    if p:
                        self.priority.append(("target",p["engineFrame"],label))
        audit.report["targets"] = report

    def columns(self):
        result = [key for key in COUNTERS.values() if key in self.audit.report["timing"]]
        return result + (SUMMARY if self.requested else [])

    def annotate(self,rows):
        for row in rows:
            f = row.get("engineFrame")
            row.update(self.counters.get(f,{}))
            row.update(self.per_frame.get(f,{}))

    def export(self,out):
        if not self.requested:
            return
        fields = FIELDS + ([field(s,k) for s in SIDES for k in EYE] if self.audit.views else [])
        write_table(out,"targets.csv",fields,(sample for rows in self.rows.values() for sample in rows))
        if self.associations:
            write_table(out,"target-actors.csv",[*FIELDS,"actor",*COMPARE],self.associations)
        if self.spans:
            write_table(out,"target-spans.csv",
                        "marker epoch generation side first last presented status beyondFocus".split(),self.spans)
