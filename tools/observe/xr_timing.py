"""Report host and OpenXR timings separately. Loads only local JSONL files."""
from __future__ import annotations
import argparse
import json
import math
from pathlib import Path

SIDES=("left","right")


def require(test,message):
    if not test:
        raise ValueError(message)


def stats(rows):
    if not rows:
        return {"n":0}
    ordered=sorted(rows)
    return {"n":len(rows),"min":ordered[0],"p50":ordered[(len(rows)-1)//2],
            "p95":ordered[math.ceil(.95*len(rows))-1],"max":ordered[-1]}


def inspect(lines):
    latest=None
    used=False
    previous=None
    last_end=None
    records=[]
    counts={"observations":0,"rendered":0,"syncUnavailable":0,"frames":0}
    grouped={side:{"selected":0,"syncToSubmitMs":[],"syncToEndMs":[],"changeToPredictionMs":[]}
             for side in SIDES}
    for i,line in enumerate(lines,1):
        row=json.loads(line) if isinstance(line,str) else line
        def check(test,msg):require(test,f"line {i}: {msg}")
        if row["kind"]=="controller":
            counts["observations"]+=1
            counts["rendered"]+=int(row["rendered"])
            if latest:
                for side in SIDES:
                    check(row[side]["sequence"]>=latest[side]["sequence"],side+" observation reversed")
            latest=row
            used=False
            continue
        if row["kind"]!="input":
            continue
        stamp=row.get("xr")
        check(stamp is not None,"no XR host timing, record again with --xr --input-log")
        check(latest and latest["rendered"] and not used,"no unique rendered observation")
        used=True
        check(latest["epoch"]==row["epoch"],"selection crossed epoch")
        frame=row["frame"]
        check(previous is None or previous+1==frame,"nonconsecutive frame")
        previous=frame
        counts["frames"]+=1
        begin,submit,end=(stamp[k] for k in ("hostBeginReturn","hostSubmitReturn","hostEndReturn"))
        check(all(math.isfinite(t) for t in (begin,submit,end)) and begin<=submit<=end,"invalid host ordering")
        check(last_end is None or last_end<=begin,"overlapping host frames")
        check(isinstance(stamp["predictedNs"],str),"lost XrTime integer precision")
        pred=int(stamp["predictedNs"])
        a,b=latest["left"]["hostSync"],latest["right"]["hostSync"]
        check(a==b and math.isfinite(a) and a>=0,"inconsistent sync clock")
        check((not a and not any(latest[s]["focus"] for s in SIDES)) or
              (a and (last_end is None or a>=last_end) and a<=begin),"sync outside frame")
        last_end=end
        entry={"frame":frame,"presentation":row["presentation"],"epoch":row["epoch"],
               "tick":row["tick"],"transport":row["transport"],"predictedNs":str(pred),
               "beginToSubmitMs":(submit-begin)*1000,"submitToEndMs":(end-submit)*1000}
        if "periodNs" in stamp:
            interval=stamp["periodNs"]
            check(isinstance(interval,str) and interval.isascii() and interval.isdecimal()
                  and 0<int(interval)<(1<<63),"invalid display period")
            entry["periodNs"]=interval
        if a:
            entry.update(syncToBeginMs=(begin-a)*1000,syncToSubmitMs=(submit-a)*1000,syncToEndMs=(end-a)*1000)
        else:
            counts["syncUnavailable"]+=1
        for side in SIDES:
            obs=latest[side]
            check(stamp[side+"Sequence"]==obs["sequence"],side+" observation mismatched")
            check(isinstance(obs["predictedNs"],str) and pred==int(obs["predictedNs"]),side+" prediction mismatched")
            check(bool(a)==obs["focus"],side+" focus inconsistent with sync")
            active=row[side]["owner"]=="controller"
            check(not active or (a and obs["tracked"]),side+" unavailable controller selected")
            dst=grouped[side]
            if active:
                dst["selected"]+=1
                for field in ("syncToSubmitMs","syncToEndMs"):
                    dst[field].append(entry[field])
            change=obs["changeNs"]
            check(isinstance(change,str),side+" change timestamp must be an integer string")
            if obs["gripActive"] and obs["gripChanged"] and int(change):
                # XrTime predicts a display instant. A missed deadline can make this signed
                # interval negative. It never measures the time of physical display.
                offset=(pred-int(change))*1e-6
                dst["changeToPredictionMs"].append(offset)
                entry[side+"ChangeToPredictionMs"]=offset
            entry[side+"Sequence"]=obs["sequence"]
            entry[side+"Owner"]=row[side]["owner"]
        records.append(entry)
    require(records,"No selected XR frames")
    fields=("syncToBeginMs","beginToSubmitMs","syncToSubmitMs","submitToEndMs","syncToEndMs")
    host={k:stats([r[k] for r in records if k in r]) for k in fields}
    for side in SIDES:
        for k,v in grouped[side].items():
            if isinstance(v,list):grouped[side][k]=stats(v)
    result={"counts":counts,"host":host,"hands":grouped,"samples":records}
    periods=[int(r["periodNs"]) for r in records if "periodNs" in r]
    if periods:
        require(len(periods)==len(records),"Partial display period trace")
        result["display"]={"periodNs":sorted(set(periods)),
                           "changes":sum(a!=b for a,b in zip(periods,periods[1:]))}
    return result


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("input",type=Path)
    p.add_argument("--out",type=Path,help="Save per-frame values in a new JSON file.")
    args=p.parse_args()
    with args.input.open(encoding="utf-8-sig") as f:result=inspect(f)
    if args.out:
        with args.out.open("x",encoding="utf-8") as f:json.dump(result,f,indent=2,allow_nan=False)
    del result["samples"]
    print(json.dumps(result,indent=2,allow_nan=False))


if __name__=="__main__":
    main()
