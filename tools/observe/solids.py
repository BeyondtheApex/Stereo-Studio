"""Compare deformed hand and forearm surfaces with native boxes and spheres."""
from __future__ import annotations

from collections import defaultdict
from html import escape

from motion import SIDES,distance,label,natural,number,vector,write_table

FIELDS = ("frame tick epoch time_s name hand section body body_name shape gap_mm intersections crossings "
          "a_x a_y a_z b_x b_y b_z triangle_a").split()
KEY = ("epoch","actor","side","section","body","bodyName","shape")
COLUMNS = ["solidMinGapMm","solidPenetrationMm","solidCrossings","solidIntersections"]


class Solids:
    def __init__(self,audit):
        self.audit = audit
        self.by_frame = defaultdict(dict)
        self.by_pair = defaultdict(list)
        self.names = {}
        self.per_frame = {}
        self.priority = []
        self.spans = []

    def load(self):
        self.audit.load("solid_audit",FIELDS,self.observe)

    def observe(self,f,r):
        audit = self.audit
        epoch = natural(r["epoch"])
        clock = audit.align(f,r,"solid_audit",epoch)
        actor,side,section = label(r["name"]),r["hand"],r["section"]
        body,name,shape = int(r["body"]),label(r["body_name"]),r["shape"]
        if section not in ("hand","forearm") or side not in SIDES:
            raise ValueError("unknown hand or solid section")
        if body < -1 or shape not in ("box","sphere"):
            raise ValueError("unknown solid shape or identifier")
        if body == -1 and (name,shape) != ("$table","box") or body == 0 and (name,shape) != ("$prop","sphere"):
            raise ValueError("unexpected table or built-in prop identity")
        if self.names.setdefault((epoch,body),(name,shape)) != (name,shape):
            raise ValueError("solid name or shape changed within epoch")
        gap,pairs,crossings = number(r["gap_mm"]),natural(r["intersections"]),natural(r["crossings"])
        a,b = vector(r,"a"),vector(r,"b")
        if crossings>pairs:
            raise ValueError("solid crossings exceed intersections")
        sample = dict(kind="solid",engineFrame=f,tick=natural(r["tick"]),timeSeconds=number(r["time_s"]),
                      actor=actor,side=side,section=section,epoch=epoch,body=body,bodyName=name,shape=shape,
                      gapMm=gap,penetrationMm=max(0.,-gap),intersections=pairs,crossings=crossings,
                      pointA=a,pointB=b,triangleA=natural(r["triangle_a"]))
        key = tuple(sample[k] for k in KEY)
        if key in self.by_frame[f]:
            raise ValueError("duplicate solid/actor section")
        self.by_frame[f][key] = sample
        self.by_pair[key].append(sample)
        if audit.views:
            audit.views.landmarks[f].append(sample)
        def issue(kind,score=1.,**values):
            audit.issue(kind,f,score,actor=actor,side=side,field=section,body=body,other=name,
                        shape=shape,triangleA=sample["triangleA"],gapMm=gap,**values)
        if not clock.get("presented",True):
            issue("solid_offscreen")
        if audit.options.actors and actor not in audit.people.get(f,{}):
            issue("solid_actor_mismatch")
        error = abs(distance(a,b)-abs(gap))
        if error>.001:
            issue("solid_witness_mismatch",error,witnessErrorMm=error)
        if (gap>.001 and pairs) or (gap<-.001 and not crossings):
            issue("solid_count_mismatch",abs(gap),intersections=pairs,crossings=crossings)
        if body==0 and clock.get("propEnabled") is False:
            issue("solid_prop_disabled")
        if body==0 and section=="hand" and audit.mesh:
            prop = audit.mesh.by_frame.get(f,{}).get((actor,side,"prop","",""))
            if not prop or abs(prop["gapMm"]-gap)>1.e-5:
                issue("solid_mesh_mismatch",meshGapMm=prop["gapMm"] if prop else None)
        if -gap>audit.options.solid_penetration_mm:
            issue("solid_penetration",-gap,penetrationMm=-gap,pointA=a,pointB=b,
                  limitMm=audit.options.solid_penetration_mm)

    def summarize(self):
        audit = self.audit
        report = dict(frames=len(self.by_frame),samples=sum(map(len,self.by_pair.values())),
                      penetrationLimitMm=audit.options.solid_penetration_mm,pairs=[],spans=self.spans)
        expected = defaultdict(set)
        priorities = []
        for key,rows in self.by_pair.items():
            identity = dict(zip(KEY,key))
            expected[key[0]].add(key)
            span = None
            for i,row in enumerate(rows):
                f = row["engineFrame"]
                row["imageFrame"] = audit.image_id(f)
                if row["gapMm"] >= 0.:
                    span = None
                    continue
                prev = rows[i-1] if i and audit.adjacent_poses(rows[i-1]["engineFrame"],f) else None
                after = rows[i+1] if i+1<len(rows) and audit.adjacent_poses(f,rows[i+1]["engineFrame"]) else None
                if not span or not prev:
                    span = dict(identity,first=f,firstSeconds=row["timeSeconds"],minGapMm=0.,samples=0,
                                before=prev["engineFrame"] if prev else None,
                                beforeGapMm=prev["gapMm"] if prev else None)
                    self.spans.append(span)
                span.update(last=f,lastSeconds=row["timeSeconds"],samples=span["samples"]+1,
                            after=after["engineFrame"] if after else None,afterGapMm=after["gapMm"] if after else None)
                if row["gapMm"]<span["minGapMm"]:
                    span.update(minGapMm=row["gapMm"],worst=f,triangleA=row["triangleA"])
            nearest = min(rows,key=lambda row:row["gapMm"])
            report["pairs"].append(dict(identity,samples=len(rows),closest=nearest,
                intersectingFrames=sum(r["intersections"]>0 for r in rows),
                crossingFrames=sum(r["crossings"]>0 for r in rows),
                negativeFrames=sum(r["gapMm"]<0 for r in rows)))
            title = f'{nearest["actor"]} {nearest["side"]} {nearest["section"]} / {nearest["bodyName"]}'
            priorities.append((nearest["gapMm"],nearest["engineFrame"],title))
        self.priority = [("solid",f,label) for _,f,label in sorted(priorities)]
        for f,clock in audit.frames.items():
            if not clock.get("presented",True):
                continue
            rows = self.by_frame.get(f,{})
            missing = expected[clock["epoch"]]-rows.keys()
            if missing or (clock.get("propEnabled") and not any(r["body"]==0 for r in rows.values())):
                audit.issue("solid_gap",f,max(1,len(missing)),source="solid_audit",missingPairs=len(missing))
            if not rows:
                continue
            gap = min(r["gapMm"] for r in rows.values())
            self.per_frame[f] = dict(solidMinGapMm=gap,solidPenetrationMm=max(0.,-gap),
                                     solidCrossings=sum(r["crossings"] for r in rows.values()),
                                     solidIntersections=sum(r["intersections"] for r in rows.values()))
        report["negativeFrames"] = sum(r["solidMinGapMm"]<0 for r in self.per_frame.values())
        report["pairs"].sort(key=lambda r:r["closest"]["gapMm"])
        for event in audit.events:
            f = event["engineFrame"]
            if f in self.per_frame:
                event.update(self.per_frame[f],solid=min(self.by_frame[f].values(),key=lambda r:r["gapMm"]))
        for shot in audit.dynamics.shots:
            for tap in shot["taps"]:
                tap.update(self.per_frame.get(tap["engineFrame"],{}))
        audit.report["solids"] = report

    def annotate(self,rows):
        for row in rows:
            row.update(self.per_frame.get(row.get("engineFrame"),{}))

    def export(self,out):
        fields = ("engineFrame imageFrame tick timeSeconds").split()+list(KEY)
        fields += ("gapMm penetrationMm intersections crossings triangleA ax ay az bx by bz").split()
        def samples():
            for rows in self.by_frame.values():
                for item in rows.values():
                    yield dict(item,**dict(zip(("ax","ay","az","bx","by","bz"),item["pointA"]+item["pointB"])))
        write_table(out,"solids.csv",fields,samples())
        fields = list(KEY)+("before beforeGapMm first firstSeconds worst minGapMm last lastSeconds after "
                             "afterGapMm samples triangleA").split()
        write_table(out,"solid-spans.csv",fields,self.spans)


def caption(row):
    arm = "左" if row["side"]=="left" else "右"
    section = "手" if row["section"]=="hand" else "前臂"
    return escape(row["actor"])+" "+arm+section+" ↔ "+escape(row["bodyName"])


def section(data,table,anchor,number):
    if not data:
        return ""
    def witness(frame,gap):
        return f'{number(gap,4)} {anchor(frame)}' if frame is not None else "—"
    intervals = [(caption(r),witness(r["before"],r["beforeGapMm"]),anchor(r["first"]),
                  witness(r["worst"],r["minGapMm"]),anchor(r["last"]),
                  witness(r["after"],r["afterGapMm"]),r["samples"],r["triangleA"]) for r in data["spans"]]
    rows = [(caption(r),r["body"],r["shape"],r["samples"],witness(r["closest"]["engineFrame"],r["closest"]["gapMm"]),
             r["negativeFrames"],r["intersectingFrames"],r["crossingFrames"]) for r in data["pairs"]]
    return (f'<h3>实体近接</h3><p>{data["samples"]} 条测量中，{data["negativeFrames"]} 帧存在负间隙。'
            f'穿入超过 {data["penetrationLimitMm"]:g} mm 提示复核。全部负间隙区间均保留。'
            '这些间隙来自变形后三角形与实体碰撞形状，只说明几何关系，不能推导力或材料变形。</p>'
            +table("负间隙区间",("部位","前帧 mm","开始","最小间隙 mm","结束","后帧 mm","样本","三角形"),intervals)
            +table("各部位最小间隙",("部位","编号","形状","样本","最小间隙 mm","负间隙","相交帧","穿入帧"),rows))
