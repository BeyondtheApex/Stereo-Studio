"""Analyze optional actor reach targets and camera samples from CSV alone."""
from __future__ import annotations

from collections import defaultdict
import math
from html import escape

from motion import SIDES, approximately, distance, dot, extreme, flag, number, vector, write_table


def arguments(parser):
    parser.add_argument("--reach-mm",type=float,help="Maximum residual at exactly full-weight palm targets")
    parser.add_argument("--camera-step-mm",type=float,help="Maximum camera translation between adjacent displays")
    parser.add_argument("--focus-step-mm",type=float,help="Maximum absolute focus-distance step between displays")


def validate(parser,options):
    for field in ("reach_mm","camera_step_mm","focus_step_mm"):
        value=getattr(options,field)
        if value is not None and not (options.actors and 0<=value<math.inf):
            parser.error("--"+field.replace("_","-")+" needs --actors and a nonnegative finite limit")


def peak(rows,key,minimum=False):
    return extreme(((r["engineFrame"],r.get(key)) for r in rows),minimum)


class Framing:
    def __init__(self,audit):
        self.audit=audit
        self.targets=defaultdict(list)
        self.camera={}
        self.priority=[]
        self.residuals={}
        self.depth=defaultdict(list)

    def actor(self,f,row,sample):
        name=sample["actor"]
        time=sample["timeSeconds"]
        epoch=sample["epoch"]
        for side in SIDES:
            if side+"_reach" not in row:
                continue
            w=number(row[side+"_reach"])
            if w!=-1 and not 0<=w<=1:
                raise ValueError("expected a reach weight in [0,1] or -1")
            goal=vector(row,side+"_goal")
            palm=vector(row,side+"_palm")
            state="external" if w==-1 else "idle" if w==0 else "full" if w==1 else "blend"
            error=distance(goal,palm) if state=="full" else None
            sample[side+"Reach"]=w
            sample[side+"GoalErrorMm"]=error
            entry=dict(engineFrame=f,epoch=epoch,tick=sample["tick"],timeSeconds=time,actor=name,side=side,
                       state=state,weight=w,errorMm=error,goalX=goal[0],goalY=goal[1],goalZ=goal[2],
                       palmX=palm[0],palmY=palm[1],palmZ=palm[2])
            self.targets[epoch,name,side].append(entry)
            if error is not None:
                self.residuals[f]=max(error,self.residuals.get(f,0.))
                limit=self.audit.options.reach_mm
                if limit is not None and error>limit:
                    self.audit.issue("reach_error",f,error,actor=name,side=side,errorMm=error)
        if "camera_pivot_x" not in row:
            return
        eye,pivot=vector(row,"camera_eye"),vector(row,"camera_pivot")
        focus,convergence=number(row["focus_m"]),number(row["convergence_m"])
        headset=flag(row["headset"])
        if focus<0 or convergence<0:
            raise ValueError("negative focus or convergence distance")
        if f in self.camera:
            c=self.camera[f]
            if (c["headset"]!=headset or distance(c["eye"],eye)>.001 or distance(c["pivot"],pivot)>.001
                    or not approximately(c["focusM"],focus) or not approximately(c["convergenceM"],convergence)):
                self.audit.issue("camera_mismatch",f,actor=name)
                return
        else:
            c=dict(engineFrame=f,epoch=epoch,tick=sample["tick"],timeSeconds=time,headset=headset,
                   focusM=focus,convergenceM=convergence,eye=eye,pivot=pivot)
            self.camera[f]=c
        if headset:
            return
        axis=tuple(x-y for x,y in zip(pivot,eye))
        length=math.hypot(*axis)
        if length<1e-9:
            self.audit.issue("camera_axis",f)
            return
        c["axis"]=axis
        c["pivotDistanceM"]=length
        offset=tuple(x-y for x,y in zip(vector(row,"eyes"),eye))
        depth=sum(a*b for a,b in zip(axis,offset))/length
        cosine=dot(offset,axis)
        sample.update(eyeDepthM=depth,eyeAngleDeg=math.degrees(math.acos(cosine)) if cosine is not None else None,
                      focusOffsetMm=1000*(depth-focus),convergenceOffsetMm=1000*(depth-convergence))
        self.depth[epoch,name].append(sample)

    def summarize(self):
        options=self.audit.options
        if options.reach_mm is not None and not self.residuals:
            raise ValueError("--reach-mm needs at least one full-weight hand in --actors")
        if not (self.camera or self.targets) and options.camera_step_mm is None and options.focus_step_mm is None:
            return
        result=dict(reach=[],actors=[],limits=dict(reachMm=options.reach_mm,cameraStepMm=options.camera_step_mm,
                                                 focusStepMm=options.focus_step_mm))
        # Attach triangle measurements to the actual hand. The second hand in
        # an unordered pair is just as relevant as the hand that issued the query.
        surfaces=defaultdict(list)
        if self.audit.mesh:
            for m in self.audit.mesh.samples:
                f=m["engineFrame"]
                surfaces[f,m["actor"],m["side"]].append(m)
                if m["section"]=="hand":
                    surfaces[f,m["other"],m["otherSide"]].append(m)
        for (epoch,name,side),rows in self.targets.items():
            counts={k:sum(r["state"]==k for r in rows) for k in ("external","idle","full","blend")}
            largest=peak(rows,"errorMm")
            entry=dict(epoch=epoch,actor=name,side=side,counts=counts,errorMm=largest)
            result["reach"].append(entry)
            if self.audit.mesh:
                for row in rows:
                    relevant=surfaces.get((row["engineFrame"],name,side),[])
                    if relevant:
                        open_surfaces=[m for m in relevant if m["section"]!="prop"]
                        if open_surfaces:
                            row["meshCrossings"]=sum(m["crossings"] for m in open_surfaces)
                        row["propPenetrationMm"]=max((m["penetrationMm"] for m in relevant
                                                      if m["section"]=="prop"),default=None)
                full=[r for r in rows if r["state"]=="full" and "meshCrossings" in r]
                crossed=[r for r in full if r["meshCrossings"]]
                entry.update(meshSamples=len(full),crossingFrames=len(crossed))
                if crossed:
                    worst=max(crossed,key=lambda r:r["meshCrossings"])
                    entry["peakCrossing"]=worst
                    self.priority.insert(0,("reach",worst["engineFrame"],name+" "+side+" full reach and crossings"))
            if largest:
                self.priority.append(("reach",largest["engineFrame"],name+" "+side+" reach"))
        previous=None
        for f,c in self.camera.items():
            if previous and (not c["headset"] and not previous["headset"] and c["epoch"]==previous["epoch"]
                             and self.audit.adjacent_poses(previous["engineFrame"],f)):
                dt=c["timeSeconds"]-previous["timeSeconds"]
                step=distance(c["eye"],previous["eye"])
                c.update(previousEngineFrame=previous["engineFrame"],dtSeconds=dt,stepMm=step,
                         pivotStepMm=distance(c["pivot"],previous["pivot"]),
                         focusStepMm=1000*abs(c["focusM"]-previous["focusM"]),
                         convergenceStepMm=1000*abs(c["convergenceM"]-previous["convergenceM"]))
                if dt>0:
                    c["speedMps"]=.001*step/dt
                if "axis" in c and "axis" in previous:
                    cosine=dot(c["axis"],previous["axis"])
                    if cosine is not None:
                        c["turnDeg"]=math.degrees(math.acos(cosine))
                for key,kind,limit in (("stepMm","camera_step",options.camera_step_mm),
                                       ("focusStepMm","focus_step",options.focus_step_mm)):
                    if limit is not None and c[key]>limit:
                        self.audit.issue(kind,f,c[key],stepMm=c[key],previous=previous["engineFrame"])
            previous=c
        cameras=list(self.camera.values())
        summary=dict(samples=len(cameras),headset=sum(c["headset"] for c in cameras))
        for field in ("stepMm","pivotStepMm","focusStepMm","convergenceStepMm","turnDeg","speedMps"):
            summary[field]=peak(cameras,field)
        if (options.camera_step_mm is not None or options.focus_step_mm is not None) and not summary["stepMm"]:
            raise ValueError("camera limits need adjacent non-headset samples in --actors")
        for field in ("stepMm","focusStepMm"):
            if summary[field]:
                self.priority.append(("camera",summary[field]["engineFrame"],field))
        result["camera"]=summary
        for (epoch,name),rows in self.depth.items():
            result["actors"].append(dict(epoch=epoch,actor=name,samples=len(rows),
                eyeAngleDeg=peak(rows,"eyeAngleDeg",True),minDepthM=peak(rows,"eyeDepthM",True),
                maxDepthM=peak(rows,"eyeDepthM"),minFocusOffsetMm=peak(rows,"focusOffsetMm",True),
                maxFocusOffsetMm=peak(rows,"focusOffsetMm")))
        for event in self.audit.events:
            f=event["engineFrame"]
            if f in self.camera:
                event["camera"]=self.camera[f]
            if f in self.residuals:
                event["reachErrorMm"]=self.residuals[f]
        self.audit.report["framing"]=result

    def annotate(self,rows):
        for row in rows:
            f=row.get("engineFrame")
            if f in self.residuals:
                row["reachErrorMm"]=self.residuals[f]
            c=self.camera.get(f)
            if c and not c["headset"]:
                row.update(focusM=c["focusM"],convergenceM=c["convergenceM"],
                           cameraStepMm=c.get("stepMm"),focusStepMm=c.get("focusStepMm"))

    def export(self,out):
        if self.targets:
            fields=("engineFrame imageFrame epoch tick timeSeconds actor side state weight errorMm "
                    "goalX goalY goalZ palmX palmY palmZ").split()
            if self.audit.mesh:
                fields+=["meshCrossings","propPenetrationMm"]
            rows=(dict(row,imageFrame=self.audit.image_id(row["engineFrame"]))
                  for items in self.targets.values() for row in items)
            write_table(out,"reach.csv",fields,rows)
        if self.camera:
            fields=("engineFrame imageFrame epoch tick timeSeconds headset eyeX eyeY eyeZ pivotX pivotY pivotZ "
                    "focusM convergenceM pivotDistanceM previousEngineFrame dtSeconds stepMm pivotStepMm "
                    "turnDeg speedMps focusStepMm convergenceStepMm").split()
            def values():
                for frame,c in self.camera.items():
                    position=dict(zip(("eyeX","eyeY","eyeZ","pivotX","pivotY","pivotZ"),c["eye"]+c["pivot"]))
                    yield dict(c,imageFrame=self.audit.image_id(frame),**position)
            write_table(out,"camera.csv",fields,values())



def section(data,table,anchor,peak,number):
    if not data:
        return ""
    parts=[]
    rows=[]
    for item in data["reach"]:
        counts=item["counts"]
        hand=escape(item["actor"])+(" 左手" if item["side"]=="left" else " 右手")
        error=item["errorMm"]
        rows.append((item["epoch"],hand,counts["external"],counts["idle"],counts["blend"],counts["full"],
                     number(error["p95"],5) if error else "—",peak(error,5)))
    if rows:
        parts.append(table("掌心目标与实际位置",("段","手","外部接管","无约束","过渡","全权重","P95 mm","最大 mm 与帧"),rows))
        parts.append("<p>只核对权重等于 1 的掌心世界坐标。掌心目标达成时，指尖、掌缘和衣物仍可能穿过其他表面。</p>")
    rows=[]
    for item in data["reach"]:
        if not item.get("meshSamples"):
            continue
        where=escape(item["actor"])+(" 左手" if item["side"]=="left" else " 右手")
        worst=item.get("peakCrossing")
        rows.append((item["epoch"],where,item["meshSamples"],item["crossingFrames"],
                     worst["meshCrossings"] if worst else "—",anchor(worst["engineFrame"]) if worst else "—",
                     number(worst["errorMm"],6) if worst else "—"))
    parts.append(table("全权重时的网格横穿",("段","手","可比帧","横穿帧","最大三角对数","峰值帧","该帧掌心误差 mm"),rows))
    cameras=data["camera"]
    if cameras["samples"]:
        rows=[]
        for key,title in (("stepMm","镜头位置 mm"),("pivotStepMm","取景中心 mm"),("turnDeg","光轴角度 °"),
                          ("speedMps","镜头速度 m/s"),("focusStepMm","对焦距离 mm"),("convergenceStepMm","会聚距离 mm")):
            value=cameras[key]
            if value:
                rows.append((title,number(value["p95"],4),peak(value,4)))
        parts.append(table("相邻呈现间的镜头变化",("测量","P95","最大值与帧"),rows))
        parts.append(f'<p>共有 {cameras["samples"]} 次相机采样，含 {cameras["headset"]} 次头显模式的参考数值。'
                     "参考值不参与镜头步长和对焦偏移统计。跨剪切点的大变化需要结合作者标记复核。</p>")
    rows=[]
    for entry in data["actors"]:
        lo,hi=entry["minDepthM"]["value"],entry["maxDepthM"]["value"]
        front,back=entry["minFocusOffsetMm"]["value"],entry["maxFocusOffsetMm"]["value"]
        rows.append((entry["epoch"],escape(entry["actor"]),entry["samples"],peak(entry["eyeAngleDeg"],3),
                     f"{lo:.4f} … {hi:.4f}",f"{front:.2f} … {back:.2f}"))
    if rows:
        parts.append(table("双眼中心相对镜头",("段","演员","样本","最小离轴角 °","轴向深度 m","相对焦平面 mm"),rows))
        parts.append("<p>正偏移表示眼睛比焦平面更远。这里使用镜头到取景中心的轴线，不评估实际成片的锐度、遮挡或边框裁切。</p>")
    return "".join(parts)
