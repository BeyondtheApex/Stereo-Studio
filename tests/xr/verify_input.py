"""Verify a process-private STUDIO_TEST_XR_APP_HANDS trace and optional engine input log."""
from __future__ import annotations
import argparse
import csv
import re
from collections import Counter,defaultdict
import json
import math
from pathlib import Path

SIDES=("left","right")
PERIOD=11_111_111
LEVELS={
    "left": (.90,.20,.72,.90,.90,.05,.90,.40,.30,.80,0,.10,.90,.85,.75,.80,.20,.99,.99,.20,.75,None,.10,.80),
    "right":(.15,.90,.50,.50,.38,.99,.95,.95,.20,.75,0,.80,.02,.63,.70,.80,0,.90,.30,.80,.80,.80,.10,.90),
}
HELD={"left":{3,7,8,10,13,14,15,18,21,24}, "right":{2,3,4,6,10,14,15,16,20,24}}
INHIBITED={"left":{1,4,5,11,16,19,22}, "right":{7,8,11,12,17,18,21,22}}
INVALID={"left":{11,19},"right":{11,21}}
INFERRED={"left":{4},"right":{7}}
INACTIVE={"left":{11,22},"right":{11,17}}


def check(ok,detail):
    if not ok:
        raise ValueError(detail)


def close(x,y):
    return math.isclose(x,y,abs_tol=1.e-5)


def vector(a,b):
    return len(a)==len(b) and all(close(x,y) for x,y in zip(a,b))


def read(path):
    return [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines()]


def verify(device:Path,app:Path|None=None,frames:int|None=None,submitted:int|None=None):
    by_frame=defaultdict(list)
    last=0
    for record in read(device):
        i=record["frame"]
        check(i>=last and i>=1,f"device observation order at {i}")
        check(record["predictedDisplayNs"]==3_000_000_000+PERIOD*i,f"wrong prediction at {i}")
        by_frame[i].append(record)
        last=i
    check(last>=1 and list(by_frame)==list(range(1,last+1)),"missing device frame")
    if frames is not None: check(last==frames,f"expected {frames} device frames, got {last}")
    application=[r for r in read(app) if r.get("kind")=="controller"] if app else []
    if app:
        check(last<=24,"application comparison targets the scripted 24-frame interval")
        check(len(application)==last,"application dropped or duplicated a controller observation")
    counts=Counter()
    last_pulse={}
    pending=set()
    latest={}
    signals={}
    last_sync=0.
    for i,events in by_frame.items():
        def get(name,side=None):
            matches=[r for r in events if r["type"]==name and r.get("side")==side]
            check(len(matches)==1,f"expected one {name} for {side} at {i}")
            return matches[0]

        predicted=events[0]["predictedDisplayNs"]
        sync=get("sync")
        check(sync["focused"]==(i!=11),f"unexpected focus at {i}")
        final=get("frame")
        mask=0 if i==11 else 3
        check(final["poseMask"]==mask and final["gripMask"]==mask,f"incomplete sync at {i}")
        check(events[0] is sync,f"sync order at {i}")
        pulse_mask=stop_mask=0
        ended=False
        queried=set()
        for r in events:
            check(not ended or r["type"]=="stop",f"unexpected device operation after frame {i}")
            if r is final:
                ended=True
                continue
            if r["type"]=="bound":
                side=r["side"]
                check(side in SIDES and side not in queried and r["count"] in (0,1),f"bad binding query at {i}")
                queried.add(side)
                continue
            if r["type"]=="stop":
                side=r["side"]
                check(side in pending and r["stopped"]==sync["focused"],f"bad stop for {side} at {i}")
                pending.remove(side)
                counts["stopped" if r["stopped"] else "stopUnfocused"]+=1
                # Detach and recenter can stop an effect after the final xrEndFrame.
                if not ended and r["stopped"]: stop_mask|=1<<SIDES.index(side)
                continue
            if r["type"]!="pulse": continue
            side=r["side"]
            check(side in SIDES and sync["focused"],f"unexpected feedback at {i}")
            check(0<r["amplitude"]<=1 and 1_000_000<=r["durationNs"]<=80_000_000 and
                  0<=r["frequencyHz"]<=320,f"feedback bounds at {i}")
            check(side in queried and get("bound",side)["count"]>0,f"unbound feedback at {i}")
            if i<=24:
                check(i not in INVALID[side]|INFERRED[side],f"feedback on untracked {side} at {i}")
            check(r["submitted"]==(i!=13),f"focus race status at {i}")
            if not r["submitted"]:
                counts["unfocused"]+=1
                continue
            if side in last_pulse:
                t,duration=last_pulse[side]
                check(predicted-t>=max(25_000_000,2*duration),f"pulse spacing for {side} at {i}")
            last_pulse[side]=(predicted,r["durationNs"])
            pending.add(side)
            counts["submitted"]+=1
            pulse_mask|=1<<SIDES.index(side)
        check(final["pulseMask"]==pulse_mask,f"wrong pulse mask at {i}")
        check(final["stopMask"]==stop_mask,f"wrong stop mask at {i}")
        for side in SIDES:
            if i in INVALID[side]|INFERRED[side] or (i==16 and side=="left"):
                check(side not in pending,f"uncancelled vibration on {side} at {i}")

        if i>24: continue  # Extra frames in the native harness cover recenter and event loss.
        for j,side in enumerate(SIDES):
            label=f"{side} frame {i}"
            focused=i!=11
            valid=i not in INVALID[side]
            tracked=valid and i not in INFERRED[side]
            active=i not in INACTIVE[side]
            level=LEVELS[side][i-1]
            held=i in HELD[side]
            was_held=i-1 in HELD[side]
            pressed=held and not was_held
            released=not held and was_held
            cancelled=released and i not in (5,9)
            if focused:
                pose,grip=get("pose",side),get("grip",side)
                check(pose["valid"]==valid and pose["tracked"]==tracked,"device pose "+label)
                flags={(4,"left"):7,(7,"right"):11,(19,"left"):0}.get((i,side),15)
                check(pose["flags"]==flags and pose["active"]==bool(flags),"raw tracking flags "+label)
                check(grip["active"]==(not (i==17 and side=="right")),"device action "+label)
                check(grip["value"] is None if level is None else close(grip["value"],level),"device pressure "+label)
                if flags:
                    local=(.45,1.1,-.7) if j else (-.05,1.2,-.6)
                    q=(math.sqrt(.5),0,math.sqrt(.5)*(1 if j else -1),0) if valid else (0,0,0,0)
                    check(vector(pose["position"],local) and vector(pose["orientationWxyz"],q),
                          "wrong local grip coordinates "+label)
                # The simulator injects NaN into one reported value only after it has
                # evaluated the underlying .75 pressure and timestamp.
                physical=level if level is not None else .75
                if grip["active"]:
                    first=side not in signals
                    changed=not first and signals[side][0]!=physical
                    stamp=predicted-21_000_000-1000*j if first or changed else signals[side][1]
                    signals[side]=(physical,stamp)
                else:
                    signals.pop(side,None)
                    changed,stamp=False,0
                check((grip["changed"],grip["gripChangeNs"])==(changed,stamp),"device change time "+label)
            else:
                signals.pop(side,None)
                check(not any(r["type"] in ("grip","pose") for r in events),"unfocused device read")
            if not app: continue
            observed=application[i-1][side]
            expected=dict(focus=focused,poseValid=valid,tracked=tracked,gripActive=active,
                          grip=held,pressed=pressed,released=released,cancelled=cancelled,
                          armed=i not in INHIBITED[side],gripChanged=grip["changed"] if active else False)
            for key,value in expected.items():
                check(observed[key]==value,f"{key} mismatch for {label}")
            check(close(observed["gripValue"],level if active else 0.),"application pressure "+label)
            check(int(observed["changeNs"])==(grip["gripChangeNs"] if active else 0),"physical timestamp "+label)
            check(int(observed["predictedNs"])==predicted,"pose timestamp "+label)
            if valid:
                # Default LOCAL origin at the first eye midpoint and no user yaw.
                position=[x+d for x,d in zip(pose["position"],(-.20,-.08,1.30))]
                w,x,y,z=pose["orientationWxyz"]
                rotation=[x,y,z,w]
            else:
                position=[0,0,0]
                rotation=[0,0,0,1]
            check(vector(observed["position"],position),"world grip position "+label)
            check(vector(observed["rotation"],rotation) or vector(observed["rotation"],[-x for x in rotation]),
                  "world grip orientation "+label)
            if side in latest:
                previous=latest[side]
                check(observed["sequence"]==previous["sequence"]+1,"observation sequence "+label)
                check((observed["source"]!=previous["source"])==(side=="left" and i==16),"source handoff "+label)
                boundary=any(previous[key]!=observed[key] for key in ("source","focus","tracked","gripActive"))
                check(observed["revision"]==previous["revision"]+int(boundary),"unexpected revision "+label)
            latest[side]=observed
            counts["pressed"]+=pressed
            counts["released"]+=released
            counts["cancelled"]+=cancelled
        if app:
            check(latest["left"]["source"]!=latest["right"]["source"],"source identity shared")
            host=latest["left"]["hostSync"]
            check(host==latest["right"]["hostSync"],"both hands must share a host observation")
            if i==11: check(host==0,"unfocused sample invented a host observation")
            else:
                check(math.isfinite(host) and host>last_sync,"non-monotonic host observation")
                last_sync=host
    if last>=24: check(not pending,"feedback was not stopped on recenter or shutdown")
    if submitted is not None: check(counts["submitted"]==submitted,"submitted haptic count")
    result=dict(deviceFrames=last,applicationFrames=len(application),submitted=counts["submitted"],
                rejectedOnFocusRace=counts["unfocused"],stopped=counts["stopped"],
                stopUnfocused=counts["stopUnfocused"])
    if app: result.update(pressed=counts["pressed"],released=counts["released"],cancelled=counts["cancelled"])
    print(json.dumps(result))
    return counts



def physical_check(trace,selected,metrics,events):
    """The sphere fixture is in reach throughout, so every valid press should grab it."""
    frame=-1
    ticks=0
    held=False
    expected=[]
    frames=Counter()
    receipt=-1
    for r in trace:
        if r["kind"]=="controller": frame+=1
        elif r["kind"]=="fixed_input":
            ticks+=1
            frames[frame]+=1
            check(r["tick"]==ticks and abs(r["transport"]-ticks/120)<1.e-9,"fixed-step chronology")
            # The solver consumes the latest observation at or before its own
            # boundary. One observed cancellation belongs to just one tick.
            eligible=max(i for i,x in enumerate(selected[:frame+1]) if x["transport"]<=r["transport"]+1.e-9)
            expected_hand=dict(selected[eligible]["right"])
            if receipt==eligible: expected_hand["cancelled"]=False
            receipt=eligible
            check(r["epoch"]==selected[eligible]["epoch"] and r["right"]==expected_hand and
                  r["right"]["timestamp"]<=r["transport"]+1.e-9,
                  f"stale or future controller at tick {ticks}")
            hand=r["right"]
            check(not (hand["cancelled"] and hand["grip"]),"cancel retained grip")
            if held!=hand["grip"]:
                held=hand["grip"]
                expected.append((frame,ticks,"grab" if held else "release",hand["cancelled"],hand["owner"]))
        elif r["kind"]=="input":
            row=metrics[frame]
            check(ticks==r["tick"] and int(row["sim_steps"])==frames[frame],f"step count at frame {frame}")
            check(int(row["grabbed"])==held and int(row["body_id"])==(0 if held else 0xffffffff),
                  f"simulated object state at frame {frame}")
    actual=[]
    for e in events:
        if e["type"] not in ("grab","release"): continue
        check(e["value"]==0 and abs(e["transport"]-e["tick"]/120)<1.e-9,"event object or fixed-step time")
        if e["type"]=="release": check("cancelled" in e,"release reason not recorded")
        actual.append((e["frame"],e["tick"],e["type"],e.get("cancelled",False),e["owner"]))
    check(expected==actual,f"wrong physical transitions {actual} vs {expected}")
    result=dict(fixedInputs=ticks,grabs=sum(e[2]=="grab" for e in expected),
                releases=sum(e[2]=="release" for e in expected),cancelledReleases=sum(e[3] for e in expected))
    print(json.dumps(result))
    return result


def application_check(args,observed_counts):
    """Extra checks for the engine's 90 Hz dual-controller marker and physics QA scenes."""
    check(args.application and args.metrics and args.events and args.ir,
          "scene verification needs --application, --csv, --events and --ir")
    trace=read(args.application)
    controls=[r for r in trace if r["kind"]=="controller"]
    selected=[r for r in trace if r["kind"]=="input"]
    with args.metrics.open(encoding="utf-8-sig",newline="") as rows:
        metrics=list(csv.DictReader(rows))
    check(len(controls)==len(selected)==len(metrics),"rendered, selected and CSV counts disagree")
    changes=[]
    previous={}
    last_pose={}
    previous_display=-math.inf
    for i,(state,use,row) in enumerate(zip(controls,selected,metrics)):
        when=i*PERIOD/1.e9
        check(state["rendered"] and state["epoch"]==use["epoch"] and int(row["frame"])==i,
              f"app frame mapping at {i}")
        check(abs(use["transport"]-when)<1.e-8 and abs(float(row["input_s"])-when)<1.e-8,
              f"transport did not follow the mock prediction at {i}")
        tick=use["tick"]
        check(int(row["tick"])==tick==math.floor((use["transport"]+1.e-9)*120),
              f"120 Hz step at {i}")
        check(close(float(row["sim_s"]),tick/120) and int(row["xr_predicted_ns"])==3_000_000_000+(i+1)*PERIOD,
              f"CSV prediction or simulation clock at {i}")
        display=float(row["display_s"])
        check(math.isfinite(display) and display>previous_display,f"host display time at {i}")
        previous_display=display
        for side in SIDES:
            measurement=state[side]
            target=use[side]
            label=f"{side} at app frame {i}"
            owner="controller" if measurement["tracked"] else "unavailable"
            check(target["owner"]==owner and target["grip"]==measurement["grip"] and
                  target["cancelled"]==measurement["cancelled"],"selected input "+label)
            check(close(target["timestamp"],when),"selected time "+label)
            if measurement["tracked"]: last_pose[side]=measurement
            check(target["targeted"] and vector(target["position"],last_pose[side]["position"]) and
                  vector(target["rotation"],last_pose[side]["rotation"]),"held target pose "+label)
            prefix="left_" if side=="left" else ""
            check(int(row[prefix+"owner"])==(4 if measurement["tracked"] else 5),"CSV owner "+label)
            # The left-hand animation curve records finger closure, not button pressure.
            check((float(row[prefix+"grip"])>.5)==target["grip"],"CSV grip "+label)
            if side=="right":
                check(vector([float(row["target_"+c]) for c in "xyz"],target["position"]),"CSV target "+label)
            if previous.get(side)!=owner:
                changes.append((i,side,owner))
                previous[side]=owner

    events=read(args.events)
    changes_recorded=[(e["frame"],e["hand"],e["owner"]) for e in events if e["type"]=="ownership"]
    check(sorted(changes)==sorted(changes_recorded),"ownership changes do not match selected input")
    ir=json.loads(args.ir.read_text(encoding="utf-8-sig"))["sequence"]
    marker_events=[e for e in events if e["type"]=="marker"]
    expected_markers=[]
    physics=None
    if any(rule["on"] in ("grab","release") for rule in ir["pulses"]):
        physics=physical_check(trace,selected,metrics,events)
    for mark in ir.get("markers",[]):
        index=next((i for i,r in enumerate(selected) if r["transport"]+1.e-9>=mark["at"]),None)
        if index is not None: expected_markers.append((index,mark["name"],mark["at"]))
    check(expected_markers==[(e["frame"],e["name"],e["transport"]) for e in marker_events],
          "marker identity or transport boundary")
    expected={}
    for e in events:
        if e.get("cancelled"): continue
        for rule in ir["pulses"]:
            check(rule["on"] in ("marker","grab","release"),"unexpected event in XR QA scene")
            if rule["on"]!=e["type"] or (rule["on"]=="marker" and rule["marker"]!=e["name"]): continue
            key=(e["frame"]+1,rule["hand"])
            if key not in expected or rule["amplitude"]>expected[key]["amplitude"]:
                expected[key]=rule
    device=read(args.runtime)
    queries=[(e["frame"],e["side"]) for e in device if e["type"]=="bound"]
    check(len(queries)==len(set(queries)) and set(queries)<=set(expected),"extra device query or feedback on cancellation")
    submitted={}
    for event in (r for r in device if r["type"]=="pulse" and r["submitted"]):
        submitted[event["side"],event["frame"]]=event["durationNs"]
    limited=0
    last={}
    for key in sorted(expected):
        frame,side=key
        current=controls[frame-1][side]
        if not current['focus'] or not current['tracked']:
            check(key not in queries,'feedback queried a lost or unfocused controller')
            continue
        if side in last:
            previous_frame,duration=last[side]
            if (frame-previous_frame)*PERIOD<max(25_000_000,2*duration):
                check(key not in queries,"feedback was not rate limited")
                limited+=1
                continue
        check(key in queries,f"missing feedback query for {side} at device frame {frame}")
        if (side,frame) in submitted: last[side]=frame,submitted[side,frame]
    bound={(e["frame"],e["side"]) for e in device if e["type"]=="bound" and e["count"]}
    received=set()
    for event in (r for r in device if r["type"]=="pulse"):
        key=(event["frame"],event["side"])
        check(key in bound and key not in received,"extra or duplicate device pulse")
        received.add(key)
        rule=expected[key]
        check(close(event["amplitude"],rule["amplitude"]) and close(event["frequencyHz"],rule.get("hz",0)) and
              event["durationNs"]==round(rule["seconds"]*1e6)*1000,"device pulse properties differ from event rule")
    check(bound==received,"bound marker did not reach the runtime")
    if args.log:
        log=args.log.read_text(encoding="utf-8-sig",errors="replace")
        summary=re.search(r"feedback requested=(\d+) submitted=(\d+) limited=(\d+) failed=(\d+)",log)
        check(summary and tuple(map(int,summary.groups()))==(len(expected),observed_counts["submitted"],limited,0),
              "application feedback summary")
        if physics:
            totals=re.search(r"physics steps=(\d+) grabs=(\d+) releases=(\d+)",log)
            check(totals and tuple(map(int,totals.groups()))==tuple(physics[k] for k in ("fixedInputs","grabs","releases")),
                  "physics summary")
        check("Vulkan errors=0 warnings=0" in log and "dropped_events=0" in log,"validation or event loss")
    result=dict(selected=len(selected),ownershipChanges=len(changes),markerEvents=len(marker_events),
                deviceQueries=len(queries),devicePulses=len(received),limited=limited)
    if physics: result.update(physics)
    print(json.dumps(result))
    return result


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime",type=Path,required=True,help="JSONL from STUDIO_TEST_XR_APP_TRACE")
    parser.add_argument("--application",type=Path,help="Engine controller JSONL, default world origin")
    parser.add_argument("--frames",type=int)
    parser.add_argument("--submitted",type=int)
    parser.add_argument("--csv",dest="metrics",type=Path,help="Engine CSV of a marker-driven or in-reach sphere XR QA scene")
    parser.add_argument("--events",type=Path)
    parser.add_argument("--ir",type=Path)
    parser.add_argument("--log",type=Path)
    args=parser.parse_args()
    counts=verify(args.runtime,args.application,args.frames,args.submitted)
    if any((args.metrics,args.events,args.ir,args.log)): application_check(args,counts)
