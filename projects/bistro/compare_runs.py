"""Freeze or compare two Bistro reports. Refuse to mix workloads or references."""
import argparse
import json
import math
from pathlib import Path
from statistics import mean

SCHEMA="bistro-compare-v1"
MODES=("native","fsr","stereo","stereo-fsr")

def snapshot(report):
    if report.get("format")==SCHEMA:
        return report
    source=report["provenance"]
    hardware=report["hardware"]
    identity=dict(gpu=report["adapter"],driver=report["driver"],cpu=hardware["cpu"],
                  displayDriver=next(d["DriverVersion"] for d in hardware["drivers"] if d["Name"]==report["adapter"]),
                  os=hardware["os"],asset=source["asset"],assets=source["assetsSha256"],
                  sdk=source["sdk"],scene=source["scene"],
                  binary=report["package"]["dependencies"][0]["sha256"],
                  routes=report["parameters"],references=report["references"])
    builds={k:source[k] for k in ("player","program")}
    builds["pass"]=report["package"]["library"]["sha256"]
    builds["plans"]={k:v["plan"] for k,v in report["perf"].items()}
    runs={}
    quality={}
    for mode in MODES:
        runs[mode]=[]
        for key in ("perf","repeats"):
            p=report[key][mode]
            if (p["count"],p["warmup"])!=(1800,120) or p["plan"]!=builds["plans"][mode]:
                raise ValueError("Unexpected frame count or plan for "+mode)
            runs[mode].append(dict(gpu=p["gpuMs"]["mean"],gpu95=p["gpuMs"]["p95"],
                                   gpu99=p["gpuMs"]["p99"],cpu95=p["submitMs"]["p95"],
                                   interval=p["intervalMs"]["mean"],over60=p["gpuMs"]["over"]["60Hz"]))
    for shot,q in report["shots"].items():
        quality[shot]={key:q[key]["ssim"] for key in ("native","fsr","reconstruction")}
    for frame,q in report["motion"].items():
        quality["frame"+frame]={key:q["toStationary"][key]["ssim"] for key in ("native","fsr")}
    still={mode:report["temporal"]["still-"+mode]["std"] for mode in ("native","fsr")}
    return dict(format=SCHEMA,workload=identity,build=builds,runs=runs,quality=quality,still=still)

def compare(base,candidate,percent=3.,ssim=.01,noise=.2):
    """Flag a slowdown only if both pairs agree and the delta exceeds each repeat spread."""
    a,b=snapshot(base),snapshot(candidate)
    different=[k for k in sorted(set(a["workload"])|set(b["workload"])) if a["workload"].get(k)!=b["workload"].get(k)]
    if different:
        raise ValueError("Non-comparable inputs: "+", ".join(different))
    if set(a["quality"])!=set(b["quality"]):
        raise ValueError("Different sets of camera samples")
    notes=[]
    performance={}
    for mode in MODES:
        performance[mode]={}
        for key in ("gpu","gpu95","gpu99","cpu95","interval","over60"):
            x,y=([r[key] for r in d["runs"][mode]] for d in (a,b))
            if len(x)!=2 or len(y)!=2 or not all(math.isfinite(v) and v>=0 for v in x+y):
                raise ValueError("Missing or invalid timing sample")
            step=mean(y)-mean(x)
            spread=max(abs(x[1]-x[0]),abs(y[1]-y[0]))
            rel=100*step/mean(x) if mean(x)>0 else None
            # Deadline miss counts remain raw, never used as percentages.
            if key!="over60" and min(y)>max(x) and step>max(spread,mean(x)*percent*.01):
                notes.append(f"{mode} {key} +{rel:.2f}%")
            performance[mode][key]=dict(before=mean(x),after=mean(y),delta=step,
                                        repeatSpread=spread,percent=rel if key!="over60" else None)
    quality={}
    for shot,ref in a["quality"].items():
        if set(ref)!=set(b["quality"][shot]):
            raise ValueError("Mismatched image comparison for "+shot)
        quality[shot]={}
        for key,value in ref.items():
            diff=b["quality"][shot][key]-value
            if not math.isfinite(diff):
                raise ValueError("Invalid SSIM")
            if diff < -ssim:
                notes.append(f"{shot} {key} SSIM {diff:+.4f}")
            quality[shot][key]=diff
    still={mode:b["still"][mode]-v for mode,v in a["still"].items()}
    for mode,delta in still.items():
        if not math.isfinite(delta):
            raise ValueError("Invalid temporal sigma")
        if delta>noise:
            notes.append(f"{mode} temporal sigma {delta:+.4f}")
    return dict(performance=performance,ssimDelta=quality,stillDelta=still,review=notes,
                changed=[k for k,v in a["build"].items() if v!=b["build"][k]])

def read(path):
    return json.loads(path.read_bytes())

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("report",type=Path,help="Current results/measurements.json")
    action=parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--freeze",type=Path,help="Write a new, compact baseline without overwriting an earlier one")
    action.add_argument("--against",type=Path,help="Earlier measurements.json or frozen baseline")
    parser.add_argument("--out",type=Path,help="Save deltas as JSON")
    parser.add_argument("--percent",type=float,default=3.)
    parser.add_argument("--ssim",type=float,default=.01)
    parser.add_argument("--noise",type=float,default=.2)
    parser.add_argument("--strict",action="store_true",help="Exit 1 if repeatable regressions need review")
    a=parser.parse_args()
    if any(not math.isfinite(x) or x<0 for x in (a.percent,a.ssim,a.noise)):
        parser.error("Expected finite, nonnegative thresholds")
    current=read(a.report)
    if a.freeze:
        with a.freeze.open("x",encoding="utf8",newline="\n") as f:
            f.write(json.dumps(snapshot(current),indent=2,allow_nan=False)+"\n")
        print("Saved",a.freeze)
        return
    if a.out and a.out.resolve() in (a.report.resolve(),a.against.resolve()):
        parser.error("Do not overwrite either input")
    try:
        delta=compare(read(a.against),current,a.percent,a.ssim,a.noise)
    except ValueError as e:
        parser.error(str(e))
    if a.out:
        a.out.write_text(json.dumps(delta,indent=2,allow_nan=False)+"\n",encoding="utf8")
    print("mode           GPU ms    GPU p95    GPU p99    CPU p95   interval    over60   (candidate - baseline)")
    for mode,metrics in delta["performance"].items():
        print(f"{mode:<12}",*(f"{m['delta']:+10.4f}" for m in metrics.values()))
    print("Changed:",", ".join(delta["changed"]) or "none")
    print("Review:",", ".join(delta["review"]) or "none")
    if a.strict and delta["review"]:
        raise SystemExit(1)

if __name__=="__main__":
    main()
