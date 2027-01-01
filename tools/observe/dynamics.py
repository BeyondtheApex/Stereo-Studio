"""Offline kinematics and diagnostic probes. Never infer a contact from a center distance."""
from __future__ import annotations

from bisect import bisect_left
from collections import defaultdict
import csv
import math

from motion import (SIDES, approximately, distance, dot, extreme, flag, label, natural, number,
                    table, vector, write_table)

PROBE_FIELDS = ("frame tick time_s grabbed id hand_ball_gap_m ball_inside_count "
                "hand_table_gap_m table_inside_count").split()
BODY_FIELDS = ("epoch generation frame tick physical_s body x y z qx qy qz qw vx vy vz wx wy wz").split()
JOINT_FIELDS = ("epoch generation tick physical_s animation_s source body observed fx fy fz tx ty tz").split()
LANDMARKS = ("root","pelvis","eyes") + tuple(
    side+"_"+part for side in SIDES for part in ("sole","shoulder","elbow","wrist","palm"))
LIMITS = {
    "jump_mm": "Landmark or rigid body travel between sampled positions in mm",
    "speed_mps": "Landmark or rigid body speed in m/s",
    "delta_v_mps": "Magnitude of velocity-vector change in m/s, including direction reversal",
    "angular_deg_s": "Palm, elbow bend or rigid body angular speed in degrees/s",
    "joint_force_n": "Observed solver force magnitude in newtons",
    "joint_torque_nm": "Observed solver torque magnitude in newton metres",
    "grip_gap_mm": "Positive hand-to-ball gap when holding the built-in ball (default 2 mm)",
}


def arguments(parser):
    for name, hint in LIMITS.items():
        parser.add_argument("--"+name.replace("_","-"), type=float, default=2. if name=="grip_gap_mm" else None, help=hint)


def validate(parser, options):
    for field in LIMITS:
        value = getattr(options,field)
        if value is not None and not 0 <= value < math.inf:
            parser.error("invalid --"+field.replace("_","-"))
        if value is not None and field.startswith("joint_") and not options.joints:
            parser.error("force and torque limits require --joints")
        if field not in ("grip_gap_mm","joint_force_n","joint_torque_nm") and value is not None:
            if not any((options.actors,options.bodies,options.probes)):
                parser.error("movement limits need --actors, --probes or --bodies")


def norm(v):
    h = math.hypot(*v)
    return tuple(t/h for t in v) if h > 1.e-10 else None


def diff(a,b):
    return tuple(x-y for x,y in zip(a,b))


def cross(a,b):
    return (a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0])


def optional_xyz(row,key):
    if not any(key+"_"+axis in row for axis in "xyz"):
        return None
    return vector(row,key)


def basis(along,normal):
    if along is None or normal is None:
        return None
    y = norm(along)
    x = norm(cross(along,normal))
    return (x,y,cross(x,y)) if x and y else None


def angle(a,b):
    # For the relative rotation, trace - 1 = 2 cos(theta) and the
    # antisymmetric part has axial vector 2 sin(theta) * axis.
    # atan2 also resolves tiny real steps near 0 and near a half-turn.
    trace = sum(sum(x*y for x,y in zip(u,v)) for u,v in zip(a,b))
    skew = tuple(sum(component) for component in zip(*(cross(u,v) for u,v in zip(a,b))))
    return math.degrees(math.atan2(math.hypot(*skew),trace-1.))


def peak(rows, field, minimum=False):
    return extreme(((r["engineFrame"],r.get(field)) for r in rows), minimum)


def strongest(rows,key):
    return max((r for r in rows if r.get(key) is not None),key=lambda r:r[key],default=None)


def axes(row,prefix):
    return tuple(number(row[prefix+k]) for k in "xyz")


class Dynamics:
    def __init__(self, audit):
        self.audit=audit
        self.config=audit.options
        self.history={}
        self.motion=defaultdict(list)
        self.probes={}
        self.bodies=defaultdict(list)
        self.body_frames={}
        self.event_data=defaultdict(dict)
        self.reactions=defaultdict(list)
        self.frame_reactions=defaultdict(list)
        self.by_tick=defaultdict(list)
        self.shots=[]
        self.links=defaultdict(list)
        self.priority=[]
        self.report=dict(landmarks=[],isolatedSteps=[],bodies=[],joints=[],exposures=self.shots,
                         limits={k:getattr(self.config,k) for k in LIMITS})

    def threshold(self, topic, row, **identity):
        fields = (("travelMm","jump_mm","jump"),("speedMps","speed_mps","speed"),
                  ("deltaVMps","delta_v_mps","velocity_change"),("angularDegS","angular_deg_s","rotation"))
        for key,option,suffix in fields:
            limit = getattr(self.config,option)
            value = row.get(key)
            if limit is not None and value is not None and value>limit:
                self.audit.issue(topic+"_"+suffix,row["engineFrame"],value,**identity,**{key:value},
                                 previousEngineFrame=row["previousEngineFrame"],limit=limit)

    def landmark(self, actor, name, frame, clock, position, orientation=None, bend=None):
        key=actor,name
        t=clock["time"]
        stamp=dict(engineFrame=frame,epoch=clock["epoch"],tick=clock["tick"],timeSeconds=t,
                   actor=actor,landmark=name,bendDeg=bend)
        speed=None
        last=self.history.get(key)
        if last:
            p,old,axes,before=last
            dt=t-p["timeSeconds"]
            if (dt>1.e-9 and p["epoch"]==clock["epoch"] and p["tick"]<=clock["tick"]
                    and self.audit.adjacent_poses(p["engineFrame"],frame)):
                speed=tuple(v/dt for v in diff(position,old))
                stamp.update(previousEngineFrame=p["engineFrame"],dt=dt,travelMm=distance(position,old),
                             speedMps=math.hypot(*speed),vx=speed[0],vy=speed[1],vz=speed[2])
                if before is not None:
                    delta=math.dist(speed,before)
                    stamp.update(deltaVMps=delta,accelerationMps2=2*delta/(dt+p["dt"]))
                if orientation and axes:
                    stamp["angularDegS"]=angle(orientation,axes)/dt
                if bend is not None and p["bendDeg"] is not None:
                    stamp["angularDegS"]=abs(bend-p["bendDeg"])/dt
                self.threshold("landmark",stamp,actor=actor,field=name)
        self.history[key]=(stamp,position,orientation,speed)
        self.motion[key].append(stamp)
        info=self.event_data[frame]
        for field in ("speedMps","deltaVMps","angularDegS","travelMm"):
            if field in stamp and stamp[field]>info.get(field,{}).get("value",-1):
                info[field]=dict(actor=actor,landmark=name,value=stamp[field],previousEngineFrame=stamp["previousEngineFrame"])

    def actor(self, frame, row):
        clock=dict(time=number(row["time_s"]),tick=natural(row["tick"]),epoch=natural(row["epoch"]))
        points={k:optional_xyz(row,k) for k in LANDMARKS}
        for name,position in points.items():
            if position is None:
                continue
            orientation=bend=None
            side=name.split("_",1)[0]
            if name.endswith("_palm"):
                orientation=basis(optional_xyz(row,side+"_fingers"),optional_xyz(row,side+"_normal"))
            elif name.endswith("_elbow"):
                start=points[side+"_shoulder"]
                end=points[side+"_wrist"]
                if start and end:
                    value=dot(diff(position,start),diff(end,position))
                    if value is not None:
                        bend=math.degrees(math.acos(value))
            self.landmark(row["name"],name,frame,clock,position,orientation,bend)

    def probe(self,frame,row):
        if frame in self.probes:
            raise ValueError(f"duplicate probe frame {frame}")
        clock=self.audit.align(frame,row,"probes")
        grabbed=flag(row["grabbed"])
        body=natural(row["id"]) if grabbed else None
        if grabbed and body==4294967295:
            raise ValueError("grabbed probe has no body")
        def mm(field):
            return number(row[field])*1000 if row.get(field) else None
        ball=mm("hand_ball_gap_m")
        sample=dict(engineFrame=frame,tick=clock["tick"],epoch=clock["epoch"],timeSeconds=clock["time"],
                    grabbed=grabbed,body=body,ballGapMm=ball,gripGapMm=ball if body==0 else None,
                    ballInside=natural(row["ball_inside_count"]),tableGapMm=mm("hand_table_gap_m"),
                    tableInside=natural(row["table_inside_count"]),
                    bodyTableInside=natural(row["body_table_inside_count"]) if row.get("body_table_inside_count") else None,
                    bodyTableOverlapMm=mm("body_table_overlap_m"))
        for side in SIDES:
            if row.get(side+"_plant"):
                sample[side+"Plant"]=flag(row[side+"_plant"])
        if self.probes:
            prior=next(reversed(self.probes.values()))
            if prior["epoch"]==clock["epoch"] and self.audit.adjacent_poses(prior["engineFrame"],frame):
                for side in SIDES:
                    field=side+"Plant"
                    if field in sample and field in prior and sample[field]!=prior[field]:
                        sample[side+"Transition"]="plant" if sample[field] else "lift"
        if clock.get("grabbed") is not None and (
                clock["grabbed"]!=grabbed or (grabbed and clock.get("bodyId") not in (None,body))):
            self.audit.issue("probe_grab_mismatch",frame,grabbed=grabbed,body=body)
        if body==0 and ball is not None and ball>self.config.grip_gap_mm:
            self.audit.issue("grip_gap",frame,ball,gripGapMm=ball,body=0)
        for key,field in (("ball","ballGapMm"),("table","tableGapMm"),("bodyTable","bodyTableOverlapMm")):
            count=sample[key+"Inside"]
            if count:
                self.audit.issue("probe_overlap",frame,abs(sample[field] or 0),field=key,vertices=count,
                                 **{field:sample[field]})
        people=self.audit.people.get(frame,{})
        lead=next(iter(people),"$lead")
        for field,name in (("root","root"),("hips","pelvis"),("right_shoulder","right_shoulder"),
                           ("right_sole","right_sole"),("left_sole","left_sole"),("elbow","right_elbow"),
                           ("right_knee","right_knee"),("left_knee","left_knee"),
                           ("palm","right_palm"),("left_palm","left_palm")):
            p=optional_xyz(row,field)
            if p is None:
                continue
            if people and name.endswith("_palm"):
                delta=distance(people[lead][1][name.split("_")[0]][0],p)
                if delta>.1:
                    self.audit.issue("probe_pose_mismatch",frame,delta,field=name,errorMm=delta)
            if not self.config.actors or name.endswith("_knee"):
                rot=basis(optional_xyz(row,"along"),optional_xyz(row,"normal")) if field=="palm" else None
                self.landmark(lead,name,frame,clock,p,rot)
        self.probes[frame]=sample
        self.event_data[frame]["probe"]=sample

    def body(self,frame,row):
        epoch,generation,tick,body=(natural(row[k]) for k in ("epoch","generation","tick","body"))
        seconds=number(row["physical_s"])
        clock=self.audit.frames.get(frame)
        valid=True
        if clock:
            if (clock["tick"]!=tick or (clock["epoch"] is not None and epoch!=clock["epoch"])
                    or (clock.get("sim_s") is not None and not approximately(clock["sim_s"],seconds))):
                self.audit.issue("body_clock_mismatch",frame,field=str(body),tick=tick,epoch=epoch)
                valid=False
        elif self.config.metrics:
            self.audit.issue("missing_metrics",frame,source="bodies")
            valid=False
        identity=(epoch,generation,tick,seconds)
        if self.body_frames.setdefault(frame,identity)!=identity:
            raise ValueError("body rows disagree on snapshot")
        rows=self.bodies[epoch,generation,body]
        p=axes(row,"")
        quat=norm(tuple(number(row["q"+axis]) for axis in "xyzw"))
        if not quat:
            raise ValueError("zero body quaternion")
        v,w=axes(row,"v"),axes(row,"w")
        item=dict(epoch=epoch,generation=generation,body=body,engineFrame=frame,tick=tick,seconds=seconds,
                  vx=v[0],vy=v[1],vz=v[2],wx=w[0],wy=w[1],wz=w[2],
                  speedMps=math.hypot(*v),angularDegS=math.degrees(math.hypot(*w)),previousEngineFrame=None)
        if rows:
            prev=rows[-1]
            if frame==prev["engineFrame"]:
                raise ValueError(f"duplicate body {body} at frame {frame}")
            dt=seconds-prev["seconds"]
            pos,orientation,velocity,omega=self.history["body",epoch,generation,body]
            qcos=abs(dot(orientation,quat)) # q and -q are the same orientation.
            if tick<prev["tick"] or dt<0 or ((tick==prev["tick"])!=(dt==0)):
                self.audit.issue("body_clock_reversal",frame,field=str(body),tick=tick)
                valid=False
            elif dt==0:
                if (distance(p,pos)>.001 or qcos<1.-1.e-9 or math.dist(v,velocity)>1.e-6
                        or math.dist(w,omega)>1.e-6):
                    self.audit.issue("body_tick_changed",frame,field=str(body),tick=tick)
                    valid=False
            elif frame==prev["engineFrame"]+1:
                dv=math.dist(v,velocity)
                item.update(previousEngineFrame=prev["engineFrame"],dt=dt,travelMm=distance(p,pos),
                            deltaVMps=dv,accelerationMps2=dv/dt,angularDeltaDegS=math.degrees(math.dist(w,omega)),
                            poseAngularDegS=math.degrees(2*math.acos(qcos))/dt)
        self.history["body",epoch,generation,body]=(p,quat,v,w)
        self.audit.tracking.body(frame,item,p,quat,valid)
        self.threshold("body",item,field=str(body),body=body)
        rows.append(item)
        self.event_data[frame].setdefault("bodies",[]).append(item)

    def exposures(self):
        # A photographic frame is an anchor. Its contributing renders can lie
        # on either side and are often absent from the presentation sequence.
        for frame,shot in self.audit.images.items():
            sh=shot.shutter
            if sh is None:
                continue
            if not isinstance(sh,dict) or not isinstance(sh.get("taps"),list) or not 1<=len(sh["taps"])<=128:
                raise ValueError(f"invalid shutter metadata for frame {frame}")
            try:
                index=natural(sh["exposureIndex"])
                start,end=(number(sh[k]) for k in ("openSeconds","closeSeconds"))
                if start>=end:
                    raise ValueError("invalid shutter offsets")
                taps=[]
                for t in sh["taps"]:
                    f,v,tick=(natural(t[k]) for k in ("frame","version","tick"))
                    seconds,animation,w=(number(t[k]) for k in ("seconds","animationSeconds","weight"))
                    if w<=0 or (taps and (f<=taps[-1]["engineFrame"] or seconds<=taps[-1]["seconds"]
                                           or tick<taps[-1]["tick"])):
                        raise ValueError("unmerged tap times, reversed tick or nonpositive weight")
                    sample=dict(engineFrame=f,version=v,tick=tick,seconds=seconds,animationSeconds=animation,weight=w)
                    m=self.audit.render_clocks.get(f)
                    if self.config.metrics and m is None:
                        self.audit.issue("shutter_missing_metric",frame,sampleEngineFrame=f)
                    elif self.config.views and m is None:
                        self.audit.issue("shutter_missing_view",frame,sampleEngineFrame=f)
                    if m:
                        for key,expected in (("tick",tick),("version",v),("time",seconds),("animation_s",animation)):
                            value=m.get(key)
                            if value is not None and (value!=expected if key in ("version","tick") else
                                                      not approximately(value,expected)):
                                self.audit.issue("shutter_mismatch",frame,field=key,sampleEngineFrame=f,
                                                 expected=expected,observed=value)
                        sample.update(frameMs=m.get("frame_ms"),gpuMs=m.get("gpu_ms"),presented=m["presented"])
                    taps.append(sample)
                    self.links[f].append(dict(anchor=frame,exposureIndex=index,weight=w))
                if abs(math.fsum(x["weight"] for x in taps)-1)>1.e-6:
                    raise ValueError("shutter weights must sum to 1")
                exposure=dict(engineFrame=frame,seconds=shot.time,exposureIndex=index,
                              openSeconds=start,closeSeconds=end,taps=taps,
                              distinctTicks=len({x["tick"] for x in taps}),
                              centroidSeconds=math.fsum(x["seconds"]*x["weight"] for x in taps),
                              sampledSpanMs=1000*(taps[-1]["seconds"]-taps[0]["seconds"]))
                self.shots.append(exposure)
            except (TypeError,KeyError,ValueError) as exc:
                raise ValueError(f"exposure frame {frame}: {exc}") from exc

    def joint_clock(self):
        # A fixed step is published by the first engine render that reaches
        # its tick. Never substitute a previous display or another epoch.
        anchors=defaultdict(dict)
        for frame,m in self.audit.frames.items():
            if m["epoch"] is not None:
                anchors[m["epoch"]][frame]=m["tick"]
        for frame,(epoch,_,tick,_) in self.body_frames.items():
            anchors[epoch][frame]=tick
        return {epoch:sorted((tick,f) for f,tick in by_frame.items()) for epoch,by_frame in anchors.items()}

    def joint(self, row, clock):
        epoch,generation,tick=(natural(row[k]) for k in ("epoch","generation","tick"))
        seconds,animation=(number(row[k]) for k in ("physical_s","animation_s"))
        source=label(row["source"])
        body=natural(row["body"]) if row["body"] else None
        observed=flag(row["observed"])
        if source not in ("grip","handDrive","body") or (observed and source!="handDrive" and body is None):
            raise ValueError("unknown constraint source or missing body")
        rows=self.reactions[epoch,generation,source,body]
        if rows and (rows[-1]["tick"]>=tick or rows[-1]["seconds"]>=seconds):
            raise ValueError(f"duplicate or reversed {source} reaction at tick {tick}")
        published=clock.get(epoch,())
        pos=bisect_left(published,(tick,))
        frame=published_tick=None
        if pos<len(published):
            pt,f=published[pos]
            body_clock=self.body_frames.get(f)
            m=self.audit.render_clocks.get(f,{})
            sim_time=body_clock[3] if body_clock else m.get("sim_s")
            if body_clock and body_clock[1]!=generation:
                self.audit.issue("joint_generation_mismatch",f,source=source,generation=generation,
                                 expected=body_clock[1],tick=tick)
            elif sim_time is not None and pt==tick and not approximately(sim_time,seconds):
                self.audit.issue("joint_clock_mismatch",f,tick=tick,source=source)
            elif "simSteps" not in m or pt-m["simSteps"]<tick<=pt:
                frame,published_tick=f,pt
        item=dict(source=source,body=body,epoch=epoch,generation=generation,tick=tick,seconds=seconds,
                  animationSeconds=animation,engineFrame=frame,publishedTick=published_tick,observed=observed)
        if observed:
            linear,angular=axes(row,"f"),axes(row,"t")
            force,torque=math.hypot(*linear),math.hypot(*angular)
            item.update(forceN=force,torqueNm=torque,fx=linear[0],fy=linear[1],fz=linear[2],
                        tx=angular[0],ty=angular[1],tz=angular[2])
            if frame is not None:
                self.frame_reactions[frame].append(item)
            for value,limit,kind in ((force,self.config.joint_force_n,"joint_force"),
                                     (torque,self.config.joint_torque_nm,"joint_torque")):
                if limit is not None and value>limit:
                    if frame is None:
                        raise ValueError(f"{kind} exceeds limit at unmapped tick {tick}, include matching frame clocks")
                    self.audit.issue(kind,frame,value,source=source,field=str(body),body=body,tick=tick,
                                     forceN=force,torqueNm=torque,limit=limit)
            self.by_tick[epoch,tick].append(item)
        rows.append(item)

    def load(self):
        if self.config.probes:
            self.audit.load("probes",PROBE_FIELDS,self.probe)
        if self.config.bodies:
            self.audit.load("bodies",BODY_FIELDS,self.body)

    def load_joints(self):
        path=self.config.joints
        if not path:
            return
        clock=self.joint_clock()
        line=1
        try:
            for line,row in table(path,JOINT_FIELDS):
                self.joint(row,clock)
        except (ValueError,TypeError,KeyError,csv.Error) as exc:
            raise ValueError(f"{path}:{line}: {exc}") from exc

    def summarize(self):
        self.exposures()
        self.load_joints()
        # Keep the original engine frame, even for instants with no saved eye.
        for (name,point),samples in self.motion.items():
            entry=dict(actor=name,landmark=point,samples=len(samples))
            for key in ("travelMm","speedMps","deltaVMps","accelerationMps2","angularDegS"):
                entry[key]=peak(samples,key)
            self.report["landmarks"].append(entry)
            # A short, unusually fast segment merits inspection even if the
            # largest movement in the take belongs to a legitimate fast action.
            for prior,mid,after in zip(samples,samples[1:],samples[2:]):
                if "speedMps" not in prior or "speedMps" not in mid or "speedMps" not in after:
                    continue
                if mid["travelMm"]<5. or mid["speedMps"]<4*max(prior["speedMps"],after["speedMps"]):
                    continue
                step=dict(actor=name,landmark=point,engineFrame=mid["engineFrame"],
                          previousEngineFrame=mid["previousEngineFrame"],travelMm=mid["travelMm"],
                          speedMps=mid["speedMps"],priorMps=prior["speedMps"],nextMps=after["speedMps"])
                probe=self.probes.get(mid["engineFrame"],{}) if name=="$lead" else {}
                for side in SIDES:
                    k=side+"Transition"
                    if k in probe:
                        step[k]=probe[k]
                self.report["isolatedSteps"].append(step)
                mid["isolatedStep"]=True
        self.report["isolatedSteps"].sort(key=lambda x:-x["travelMm"])
        used=set()
        for s in self.report["isolatedSteps"]:
            if s["engineFrame"] in used:
                continue
            self.priority.append(("movement",s["engineFrame"],f"{s['actor']} {s['landmark']} {s['travelMm']:.1f} mm"))
            used.add(s["engineFrame"])
            if len(used)==2:
                break
        for key in ("deltaVMps","angularDegS","speedMps","travelMm"):
            top=max((r for r in self.report["landmarks"] if r[key]),key=lambda r:r[key]["value"],default=None)
            if top and top[key]["value"]>1.e-6:
                self.priority.append(("movement",top[key]["engineFrame"],f"{top['actor']} {top['landmark']} {key}"))
        if self.config.probes:
            probes=list(self.probes.values())
            held=[p for p in probes if p["body"]==0]
            record=dict(samples=len(probes),gripFrames=len(held),
                        otherBodyFrames=sum(r["body"] not in (None,0) for r in probes),
                        unmeasured=sum(r["gripGapMm"] is None for r in held),
                        minGripGapMm=peak(held,"gripGapMm",True),maxGripGapMm=peak(held,"gripGapMm"),
                        minTableGapMm=peak(probes,"tableGapMm",True),
                        ballInside=peak(probes,"ballInside"),tableInside=peak(probes,"tableInside"),
                        bodyTableInside=peak(probes,"bodyTableInside"),bodyTableOverlapMm=peak(probes,"bodyTableOverlapMm"))
            self.report["probes"]=record
            for key in ("minGripGapMm","maxGripGapMm"):
                if record[key]:
                    self.priority.append(("probe",record[key]["engineFrame"],key))
        for (epoch,generation,body),rows in self.bodies.items():
            entry=dict(epoch=epoch,generation=generation,body=body,samples=len(rows),ticks=len({r["tick"] for r in rows}))
            for key in ("travelMm","speedMps","deltaVMps","angularDegS","poseAngularDegS","angularDeltaDegS"):
                entry[key]=peak(rows,key)
            self.report["bodies"].append(entry)
            if entry["deltaVMps"]:
                self.priority.append(("body",entry["deltaVMps"]["engineFrame"],f"body {body} deltaV"))
        for (epoch,generation,source,body),rows in self.reactions.items():
            force=strongest(rows,"forceN")
            torque=strongest(rows,"torqueNm")
            entry=dict(epoch=epoch,generation=generation,source=source,body=body,samples=len(rows),
                       observed=sum(r["observed"] for r in rows),unmapped=sum(r["engineFrame"] is None for r in rows),
                       forcePeak=force,torquePeak=torque)
            self.report["joints"].append(entry)
            if force and force["engineFrame"] is not None:
                self.priority.append(("force",force["engineFrame"],f"{source} {force['forceN']:.3f} N @ tick {force['tick']}"))
        # Reserve context for the largest published reaction even if there are
        # hundreds of markers. A separate peak table retains every constraint.
        peak_force=max((r["forcePeak"] for r in self.report["joints"]
                        if r["forcePeak"] and r["forcePeak"]["engineFrame"] is not None),
                       key=lambda r:r["forceN"],default=None)
        if peak_force:
            self.priority.insert(2,("force",peak_force["engineFrame"],"peak force"))
        for event in self.audit.events:
            f=event["engineFrame"]
            sample=self.audit.frames.get(f,{})
            epoch=event["epoch"] if event["epoch"] is not None else sample.get("epoch")
            event["movement"]=self.event_data.get(f,{})
            event["fixedReactions"]=[r for r in self.by_tick.get((epoch,event["tick"]),[])
                                     if r["engineFrame"] is not None or not self.body_frames]
            event["fixedFindings"]=[]
            for key,kind,limit in (("forceN","joint_force",self.config.joint_force_n),
                                   ("torqueNm","joint_torque",self.config.joint_torque_nm)):
                if limit is not None and any(r[key]>limit for r in event["fixedReactions"]):
                    event["fixedFindings"].append(kind)
            event["publishedForcePeak"]=strongest(self.frame_reactions.get(f,[]),"forceN")
            event["exposureTaps"]=self.links.get(f,[])
            event["exactForceN"]=max((r["forceN"] for r in event["fixedReactions"]),default=None)
            event["gripGapMm"]=self.probes.get(f,{}).get("gripGapMm")
            event["peakDeltaVMps"]=event["movement"].get("deltaVMps",{}).get("value")
        for shot in self.shots:
            for tap in shot["taps"]:
                f=tap["engineFrame"]
                force=strongest(self.frame_reactions.get(f,[]),"forceN")
                if force:
                    tap.update(publishedForceN=force["forceN"],forceTick=force["tick"])
                pose=self.event_data.get(f)
                if pose and "deltaVMps" in pose:
                    tap["poseDeltaVMps"]=pose["deltaVMps"]["value"]
        if self.shots:
            shot=max(self.shots,key=lambda s:s["sampledSpanMs"])
            self.priority.append(("exposure",shot["engineFrame"],f"exposure {shot['exposureIndex']}"))
        if self.motion or self.shots or self.config.bodies or self.config.joints or self.config.probes:
            self.audit.report["dynamics"]=self.report

    def annotate(self,rows):
        photos={s["engineFrame"]:s for s in self.shots}
        for row in rows:
            frame=row.get("engineFrame")
            data=self.event_data.get(frame,{})
            for key in ("travelMm","speedMps","deltaVMps","angularDegS"):
                if key in data:
                    row["peak"+key[0].upper()+key[1:]]=data[key]["value"]
            if frame in self.probes:
                row["gripGapMm"]=self.probes[frame]["gripGapMm"]
            reaction=strongest(self.frame_reactions.get(frame,()),"forceN")
            if reaction:
                row.update(publishedForceN=reaction["forceN"],forceTick=reaction["tick"])
            if frame in photos:
                shot=photos[frame]
                row.update(exposureIndex=shot["exposureIndex"],tapCount=len(shot["taps"]),
                           distinctTicks=shot["distinctTicks"],centroidSeconds=shot["centroidSeconds"])

    def export(self,out):
        def emit(file,fields,rows):
            def indexed():
                for row in rows:
                    yield dict(row,imageFrame=self.audit.image_id(row["engineFrame"]))
            write_table(out,file,fields.split(),indexed())
        if self.motion:
            emit("landmarks.csv","engineFrame imageFrame epoch tick timeSeconds actor landmark previousEngineFrame "
                 "dt travelMm speedMps vx vy vz deltaVMps accelerationMps2 bendDeg angularDegS isolatedStep",
                 (row for samples in self.motion.values() for row in samples))
        if self.config.probes:
            emit("probes.csv","engineFrame imageFrame epoch tick timeSeconds grabbed body ballGapMm gripGapMm "
                 "ballInside tableGapMm tableInside bodyTableInside bodyTableOverlapMm leftPlant rightPlant "
                 "leftTransition rightTransition",self.probes.values())
        if self.config.bodies:
            emit("bodies.csv","engineFrame imageFrame epoch generation tick seconds body previousEngineFrame dt "
                 "travelMm speedMps vx vy vz deltaVMps accelerationMps2 wx wy wz angularDegS poseAngularDegS angularDeltaDegS",
                 (row for samples in self.bodies.values() for row in samples))
        if self.config.joints:
            emit("joints.csv","engineFrame imageFrame epoch generation tick seconds animationSeconds source body "
                 "observed publishedTick forceN torqueNm fx fy fz tx ty tz",
                 (row for samples in self.reactions.values() for row in samples))
        if self.shots:
            fields="exposureIndex anchor weight engineFrame version tick seconds animationSeconds presented frameMs gpuMs publishedForceN forceTick poseDeltaVMps"
            if self.config.input_log:
                fields+=" leftOwner rightOwner leftGrip rightGrip leftSourceSeconds rightSourceSeconds"
            if self.config.mesh_audit:
                fields+=" meshGapMm meshIntersections meshCrossings meshPropPenetrationMm"
            if self.audit.fingers:
                fields+=" "+" ".join(self.audit.fingers.columns)
            if self.config.views:
                fields+=" viewFocusM viewConvergenceM viewIpdMm viewHeadset presentation"
            fields+=" "+" ".join(self.audit.tracking.columns())
            if self.audit.turns:
                fields+=" peakPalmStepDeg peakGazeStepDeg"
            if self.audit.solids:
                fields+=" solidMinGapMm solidPenetrationMm solidCrossings solidIntersections"
            if self.audit.stage:
                fields+=" "+" ".join(self.audit.stage.columns)
            write_table(out,"exposures.csv",fields.split(),
                        (dict(t,exposureIndex=s["exposureIndex"],anchor=s["engineFrame"]) for s in self.shots for t in s["taps"]))
