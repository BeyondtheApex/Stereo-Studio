"""Inspect unsigned hand-to-rendered-mesh gaps without attributing group counts to one face."""
from __future__ import annotations

from collections import defaultdict
from html import escape

from motion import SIDES,distance,label,natural,number,vector,write_table

FIELDS = ("frame tick epoch time_s name hand section group body body_name instance instance_name "
          "gap_mm intersections crossings a_x a_y a_z b_x b_y b_z triangle_a triangle_b").split()
KEY = ("epoch","actor","side","section","group","body","bodyName")
GROUPS = {"static":"静态场景","body":"本体","parts":"附属件"}
COLUMNS = ["stageMinGapMm","stageIntersections","stageCrossings","stagePartsCrossings"]
EYE_FIELDS = [s+k for s in SIDES for k in ("AStatus","BStatus","AZStatus","BZStatus","AZDeltaMm","BZDeltaMm")]


def body_id(group,raw):
    body = int(raw)
    minimum = {"static":-2,"body":-1,"parts":0}.get(group)
    if minimum is None or body<minimum or (group=="static" and body!=-2):
        raise ValueError("invalid stage group or parent")
    return body


def validate(parser,options):
    for actor,side,section,group,body,frame in options.inspect_stage or ():
        try:
            natural(frame)
            body_id(group,body)
        except (TypeError,ValueError):
            parser.error("--inspect-stage expects static -2, body ID >= -1 or parts ID >= 0 and a nonnegative frame")
        if not (options.stage_audit and actor and side in SIDES and section in ("hand","forearm")):
            parser.error("--inspect-stage needs --stage-audit, actor, left or right, hand or forearm, group, body and frame")


def rank(r):
    return -r["crossings"],r["gapMm"],-r["intersections"]


def adjacent(audit,rows,i):
    f = rows[i]["engineFrame"]
    for j in (i-1,i+1):
        if 0<=j<len(rows):
            other = rows[j]["engineFrame"]
            if audit.adjacent_poses(min(f,other),max(f,other)):
                yield rows[j]
                continue
        yield None


class Stage:
    columns = COLUMNS

    def __init__(self,audit):
        self.audit = audit
        self.by_frame = defaultdict(dict)
        self.by_pair = defaultdict(list)
        self.names = {}
        self.instances = {}
        self.per_frame = {}
        self.priority = []
        self.spans = []

    def load(self):
        self.audit.load("stage_audit",FIELDS,self.observe)

    def observe(self,f,r):
        audit = self.audit
        epoch = natural(r["epoch"])
        clock = audit.align(f,r,"stage_audit",epoch)
        actor,side,section = label(r["name"]),r["hand"],r["section"]
        if section not in ("hand","forearm") or side not in SIDES:
            raise ValueError("unknown stage arm or section")
        group = r["group"]
        body,name = body_id(group,r["body"]),label(r["body_name"])
        instance,observed = int(r["instance"]),label(r["instance_name"])
        if body in (-2,-1,0) and name!={-2:"$stage",-1:"$hand",0:"$prop"}[body]:
            raise ValueError("unexpected built-in stage parent")
        if (group=="body" and (instance,observed)!=(body,name) or
                group!="body" and (instance<=0 or instance==body)):
            raise ValueError("invalid stage witness instance")
        if self.names.setdefault((epoch,body),name)!=name:
            raise ValueError("stage parent changed within epoch")
        identity = group,body,observed
        if self.instances.setdefault((epoch,instance),identity)!=identity:
            raise ValueError("stage instance changed within epoch")
        gap,pairs,crossings = number(r["gap_mm"]),natural(r["intersections"]),natural(r["crossings"])
        a,b = vector(r,"a"),vector(r,"b")
        if gap<0 or crossings>pairs:
            raise ValueError("stage gaps are unsigned and crossings cannot exceed intersections")
        row = dict(kind="stage",engineFrame=f,tick=natural(r["tick"]),timeSeconds=number(r["time_s"]),
                   actor=actor,side=side,section=section,epoch=epoch,body=body,bodyName=name,group=group,
                   instance=instance,instanceName=observed,gapMm=gap,intersections=pairs,crossings=crossings,
                   pointA=a,pointB=b,triangleA=natural(r["triangle_a"]),triangleB=natural(r["triangle_b"]))
        key = tuple(row[k] for k in KEY)
        if key in self.by_frame[f]:
            raise ValueError("duplicate stage group/actor section")
        self.by_frame[f][key] = row
        self.by_pair[key].append(row)
        if audit.views:
            audit.views.landmarks[f].append(row)
        def issue(kind,score=1.,**values):
            audit.issue(kind,f,score,actor=actor,side=side,field=section,body=body,other=name,
                        group=group,instance=instance,instanceName=observed,triangleA=row["triangleA"],
                        triangleB=row["triangleB"],gapMm=gap,intersections=pairs,crossings=crossings,**values)
        if not clock.get("presented",True):
            issue("stage_offscreen")
        if audit.options.actors and actor not in audit.people.get(f,{}):
            issue("stage_actor_mismatch")
        if body==0 and clock.get("propEnabled") is False:
            issue("stage_prop_disabled")
        delta = abs(distance(a,b)-gap)
        if delta>.001:
            issue("stage_witness_mismatch",delta,witnessErrorMm=delta)
        if (gap==0)!=(pairs>0):
            issue("stage_count_mismatch")
        # A single signed collision proxy can differ from the tessellated core
        # and its attached ornaments. The built-in -1 IDs have different meanings.
        if audit.solids and body>=0:
            proxy = audit.solids.names.get((epoch,body))
            solid = (audit.solids.by_frame.get(f,{}).get((epoch,actor,side,section,body,*proxy))
                     if proxy else None)
            if solid:
                if solid["bodyName"]!=name:
                    issue("stage_parent_mismatch",solidName=solid["bodyName"])
                else:
                    row["parentSolidGapMm"] = solid["gapMm"]
        if crossings:
            issue("stage_crossing",crossings,pointA=a,pointB=b,parentSolidGapMm=row.get("parentSolidGapMm"))

    def summarize(self):
        audit = self.audit
        expected = defaultdict(set)
        report = dict(frames=len(self.by_frame),samples=sum(map(len,self.by_pair.values())),pairs=[],spans=self.spans)
        for key,rows in self.by_pair.items():
            identity = dict(zip(KEY,key))
            expected[key[0]].add(key)
            span = None
            switches = 0
            for i,r in enumerate(rows):
                f = r["engineFrame"]
                r["imageFrame"] = audit.image_id(f)
                prev,nxt = adjacent(audit,rows,i)
                switches += int(prev is not None and prev["instance"]!=r["instance"])
                if not r["crossings"]:
                    span = None
                    continue
                if span is None or not prev:
                    span = dict(identity,first=f,firstSeconds=r["timeSeconds"],samples=0,crossings=0,
                                before=prev["engineFrame"] if prev else None,beforeGapMm=prev["gapMm"] if prev else None)
                    self.spans.append(span)
                span.update(last=f,lastSeconds=r["timeSeconds"],samples=span["samples"]+1,
                            after=nxt["engineFrame"] if nxt else None,afterGapMm=nxt["gapMm"] if nxt else None)
                if r["crossings"]>span["crossings"]:
                    span.update(peak=f,gapMm=r["gapMm"],instance=r["instance"],instanceName=r["instanceName"],
                                triangleA=r["triangleA"],triangleB=r["triangleB"],crossings=r["crossings"],
                                intersections=r["intersections"],parentSolidGapMm=r.get("parentSolidGapMm"))
            closest = min(rows,key=lambda r:r["gapMm"])
            peak = min(rows,key=rank)
            proxies = [r for r in rows if "parentSolidGapMm" in r]
            report["pairs"].append(dict(identity,samples=len(rows),closest=closest,
                maxCrossings=peak if peak["crossings"] else None,instanceSwitches=switches,
                intersectingFrames=sum(r["intersections"]>0 for r in rows),
                crossingFrames=sum(r["crossings"]>0 for r in rows),
                parentSolidSamples=len(proxies),crossingsWithClearParentFrames=(
                    sum(bool(r["crossings"]) and r["parentSolidGapMm"]>0 for r in proxies) if proxies else None)))
        report["pairs"].sort(key=lambda p:rank(p["maxCrossings"] or p["closest"]))
        for pair in report["pairs"]:
            row = pair["maxCrossings"] or pair["closest"]
            title = f'{row["actor"]} {row["side"]} {row["section"]} / {row["group"]} {row["instanceName"]}'
            self.priority.append(("stage",row["engineFrame"],title))
        for f,clock in audit.frames.items():
            if not clock.get("presented",True):
                continue
            rows = self.by_frame.get(f,{})
            missing = expected[clock["epoch"]]-rows.keys()
            if missing or not rows:
                audit.issue("stage_gap",f,max(1,len(missing)),source="stage_audit",missingGroups=len(missing))
            if not rows:
                continue
            self.per_frame[f] = dict(stageMinGapMm=min(r["gapMm"] for r in rows.values()),
                stageCrossings=sum(r["crossings"] for r in rows.values()),
                stagePartsCrossings=sum(r["crossings"] for r in rows.values() if r["group"]=="parts"),
                stageIntersections=sum(r["intersections"] for r in rows.values()))
        report["intersectingFrames"] = sum(r["stageIntersections"]>0 for r in self.per_frame.values())
        report["crossingFrames"] = sum(r["stageCrossings"]>0 for r in self.per_frame.values())
        for event in audit.events:
            f = event["engineFrame"]
            if f in self.per_frame:
                event.update(self.per_frame[f],stage=min(self.by_frame[f].values(),key=rank))
        for shot in audit.dynamics.shots:
            for tap in shot["taps"]:
                tap.update(self.per_frame.get(tap["engineFrame"],{}))
        audit.report["stage"] = report

    def projected(self,row,values):
        for endpoint,eyes in values.items():
            for side,pos in eyes.items():
                prefix = side+endpoint[-1]
                row[prefix+"Status"] = pos["status"]
                if "depth" in pos:
                    row[prefix+"ZStatus"] = pos["depth"]["status"]
                    row[prefix+"ZDeltaMm"] = pos["depth"].get("deltaMm")

    def summarize_projections(self):
        # A crossing query has a single witness, even when it reports many
        # intersecting pairs. Count queries with a valid anchor Z per eye.
        report = self.audit.report["stage"]
        crossings = [r for rows in self.by_pair.values() for r in rows if r["crossings"] and "leftAStatus" in r]
        inside = [r for r in crossings if all(r[s+p+"Status"]=="inside" for s in SIDES for p in "AB")]
        def depth_is(r,labels):
            return all(r.get(s+p+"ZStatus") in labels for s in SIDES for p in "AB")
        valid = [r for r in inside if depth_is(r,("nearer","compatible","mixed","farther"))]
        report["crossingWitnesses"] = dict(projected=len(crossings),insideBothEyes=len(inside),
            withDepthBothEyes=len(valid),nearerInBothEyes=sum(depth_is(r,("nearer",)) for r in valid))
        for span in self.spans:
            row = self.by_frame[span["peak"]][tuple(span[k] for k in KEY)]
            span.update({k:row[k] for k in EYE_FIELDS if k in row})

    def annotate(self,rows):
        for row in rows:
            row.update(self.per_frame.get(row.get("engineFrame"),{}))

    def export(self,out):
        fields = ["engineFrame","imageFrame","tick","timeSeconds",*KEY]
        fields += ("instance instanceName gapMm parentSolidGapMm intersections crossings triangleA triangleB "
                   "ax ay az bx by bz").split()
        def samples():
            for rows in self.by_frame.values():
                for row in rows.values():
                    yield dict(row,**dict(zip(("ax","ay","az","bx","by","bz"),row["pointA"]+row["pointB"])))
        extra = EYE_FIELDS if self.audit.views else []
        write_table(out,"stage.csv",fields+extra,samples())
        fields = list(KEY)+("before beforeGapMm first firstSeconds peak intersections crossings last lastSeconds "
                             "after afterGapMm samples instance instanceName triangleA triangleB parentSolidGapMm").split()
        write_table(out,"stage-spans.csv",fields+extra,self.spans)


def caption(r):
    actor = escape(r["actor"])
    side = "左" if r["side"]=="left" else "右"
    section = "手" if r["section"]=="hand" else "前臂"
    group = GROUPS[r["group"]]
    parent = "" if r["group"]=="static" else " "+escape(r["bodyName"])
    return f"{actor} {side}{section} ↔ {group}{parent}"


def witness(r):
    return (f'见证 {escape(r["instanceName"])} [{r["instance"]}] · '
            f'三角形 {r["triangleA"]} / {r["triangleB"]}')


def section(data,table,anchor,number):
    if not data:
        return ""
    def parent(r):
        return number(r["parentSolidGapMm"],4) if r.get("parentSolidGapMm") is not None else "—"
    def edge(r,key):
        return (f'{number(r[key+"GapMm"],4)} {anchor(r[key])}' if r[key] is not None else "—")
    spans = [(caption(r),edge(r,"before"),anchor(r["first"]),f'{r["crossings"]} {anchor(r["peak"])}',
              anchor(r["last"]),edge(r,"after"),r["samples"],witness(r),parent(r)) for r in data["spans"]]
    near = []
    for pair in data["pairs"]:
        r = pair["closest"]
        near.append((caption(r),pair["samples"],f'{number(r["gapMm"],4)} {anchor(r["engineFrame"])}',
                     witness(r),parent(r),pair["instanceSwitches"],pair["intersectingFrames"],
                     pair["crossingFrames"],pair["crossingsWithClearParentFrames"] if pair["parentSolidSamples"] else "—"))
    summary = ""
    evidence = data.get("crossingWitnesses")
    if evidence and evidence["projected"]:
        summary = (f'<p>{evidence["projected"]} 条横穿观测有有效视图，{evidence["insideBothEyes"]} 条最近点在两眼视锥内。'
                   f'两眼均有可用深度的 {evidence["withDepthBothEyes"]} 条中，'
                   f'{evidence["nearerInBothEyes"]} 条的两眼邻域均有更近的表面。'
                   '这些深度只描述同帧最近点。整组交叠是否在画面中可见还需检查其他位置。</p>')
    return (f'<h3>场景网格</h3><p>{data["samples"]} 条测量，{data["intersectingFrames"]} 帧含相交，'
            f'{data["crossingFrames"]} 帧含横穿。静态场景、本体与其附属件分别查询。'
            '间隙是两张表面的无符号距离。零值包括接触，不能估算穿入深度。'
            '横穿数统计同一组中相互横穿的三角形对。见证实例及局部三角形只定位最近点，可能与其他横穿位置不同。'
            '实体列是同帧同父级碰撞形状的有符号间隙。实体分离列统计它仍为正且网格横穿的帧数。</p>'
            +summary
            +table("横穿区间",("部位","前帧 mm","开始","峰值对数","结束","后帧 mm","样本","峰值帧最近点","实体 mm"),spans)
            +table("每组最近点",("部位","样本","最近 mm","见证","实体 mm","实例切换","相交帧","横穿帧","实体分离"),near))
