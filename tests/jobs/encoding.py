"""Compare the shipped encoder, its replacement and serial output on identical stereo data."""
import argparse
import itertools
import json
import math
from pathlib import Path
import re
import statistics
import subprocess
import sys
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[2]/"tools"))
from performance.host import HostCapture
from performance.trends import percentile
from workloads import identity, require, sha

TIMES = ("admissionMs","copyMs","queueMs","writeMs","latencyMs")
ARMS = ("reference","candidate","serial")
SUITES = {"sensor": ("legacy","matrix","photon"), "capture": ("all",)}


def measure(folder, suite, arm, player, dims, count, fingerprint):
    width, height = dims
    with TemporaryDirectory(dir=folder) as store:
        cmd=[str(player),store,str(width),str(height),str(count)]
        if suite=="capture":
            cmd.append("all")
        if arm=="serial":
            cmd.append("--serial")
        require(sha(player)==fingerprint,"Changed encoder")
        with subprocess.Popen(cmd,stdout=subprocess.PIPE,stderr=subprocess.STDOUT) as proc, HostCapture(proc) as host:
            try:
                output=proc.communicate(timeout=180)[0].decode("utf8")
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.communicate()
                raise
        (folder/"run.log").write_text(output,encoding="utf8")
        require(not proc.returncode and sha(player)==fingerprint,"Encoder failure or drift")
        cases={}
        for line in output.splitlines():
            if "mode=" not in line:
                continue
            fields=dict(re.findall(r"(\w+)=([^ ]+)",line))
            name=fields["mode"]
            require(name in SUITES[suite] and name not in cases,"Unexpected mode")
            if suite=="capture":
                take=re.search(r"^benchmark=(\S+)",output,re.M)[1]
                elapsed=float(fields["seconds"])*1000/count
                peak=int(fields["peakBytes"])
            else:
                take=fields["take"]
                elapsed=float(fields["per_pair_ms"])
                peak=int(fields["peak_bytes"])
            base=Path(store)/take
            report=(base/"manifest.jsonl").read_text(encoding="utf8")
            (folder/(name+".jsonl")).write_text(report,encoding="utf8")
            rows=[json.loads(r) for r in report.splitlines()]
            require(len(rows)==count and 0<elapsed<math.inf and peak>0,"Incomplete run")
            products=[]
            for i,row in enumerate(rows):
                require((row["frame"],row["index"],row["width"],row["height"],row["layers"],row["status"])==
                        (i,i,width,height,2,"written"),"Lost, skipped or rescaled packet")
                files={f:sha(base/row["path"]/f) for f in row["files"]}
                require(len(files)==(5 if name=="all" else 2),"Missing output")
                products.append(dict(meta={k:v for k,v in row.items() if k not in TIMES},files=files))
            jobs={k:int(fields[k]) for k in ("plans","dispatches","tasks","workers") if k in fields}
            if arm=="serial":
                require(jobs and not any(jobs.values()),"Serial mode admitted work")
            if arm=="candidate" and width*height*2 >= 1<<20:
                require(jobs and 0<jobs["workers"]<=3 and jobs["dispatches"]>=count and
                        jobs["tasks"]>=2*count and jobs["plans"]<=jobs["dispatches"],"Missing encoder jobs")
            (folder/(name+".outputs.json")).write_text(json.dumps(products,indent=2),encoding="utf8")
            cases[name]=dict(output=identity(products),elapsedMs=elapsed,peakBytes=peak,jobs=jobs,
                             **{k:[r[k] for r in rows] for k in TIMES})
        require(tuple(cases)==SUITES[suite],"Missing modes")
        return dict(arm=arm,host=host.result(),cases=cases)

def summarize(runs, suite):
    result={}
    for arm in ARMS:
        subset=[r for r in runs if r["arm"]==arm]
        host={k:statistics.median(r["host"][k] for r in subset)
              for k in ("cpu_ms","cycles","peak_working_set_bytes","peak_commit_bytes","wall_ms")
              if all(r["host"].get(k) is not None for r in subset)}
        cases={}
        for name in SUITES[suite]:
            require(len({r["cases"][name]["output"] for r in runs})==1,
                    f"{name} file bytes or input metadata differ across executions")
            trials=[r["cases"][name] for r in subset]
            cases[name]=dict(medianMs=statistics.median(t["elapsedMs"] for t in trials),
                             peakBytes=max(t["peakBytes"] for t in trials))
            for k in TIMES:
                values=[v for t in trials for v in t[k]]
                require(all(0<=v<math.inf for v in values),"Invalid duration")
                cases[name][k]=dict(median=statistics.median(values),p95=percentile(values),
                                    p99=percentile(values,.99),worst=max(values))
        result[arm]=dict(host=host,cases=cases)
    return result


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--reference",type=Path,required=True)
    p.add_argument("--candidate",type=Path,required=True)
    p.add_argument("--out",type=Path,required=True)
    p.add_argument("--rounds",type=int,default=6)
    p.add_argument("--pairs",type=int,default=12)
    p.add_argument("--size",nargs=2,type=int,default=(1024,576))
    args=p.parse_args()
    require(args.rounds>0 and args.pairs>0,"Specify positive counts")
    args.out.mkdir(parents=True)
    data=dict(scope="encoder",size=args.size,pairs=args.pairs,rounds=args.rounds,suites={})
    order=list(itertools.permutations(ARMS))
    for suite in SUITES:
        players={a:(args.reference if a=="reference" else args.candidate).resolve()/
                 ("studio_"+suite+"_regression.exe") for a in ARMS}
        binaries={k:sha(v) for k,v in players.items()}
        runs=[]
        for r in range(args.rounds):
            for arm in order[r%len(order)]:
                folder=args.out/suite/str(r)/arm
                folder.mkdir(parents=True)
                runs.append(measure(folder,suite,arm,players[arm],args.size,args.pairs,binaries[arm]))
                (folder/"metrics.json").write_text(json.dumps(runs[-1],indent=2),encoding="utf8")
        report=summarize(runs,suite)
        data["suites"][suite]=dict(binaries=binaries,runs=runs,summary=report)
        for arm,side in report.items():
            print(suite,arm,"ms/pair",{k:round(v["medianMs"],3) for k,v in side["cases"].items()},
                  "CPU ms",side["host"].get("cpu_ms"),flush=True)
    (args.out/"comparison.json").write_text(json.dumps(data,indent=2,allow_nan=False)+"\n",encoding="utf8")


if __name__=="__main__":
    main()
