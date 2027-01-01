"""Compare installed vs rematerialized SDK modules before any Vulkan or PhysX work."""
import argparse
import json
from pathlib import Path
import statistics
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[2]/"tools"))
from performance import players
from performance.host import HostCapture
from workloads import require, validate


def run(args):
    path=args.out.resolve()
    require(args.rounds>0 and args.rounds%2==0,"Use paired orders")
    frozen=args.frozen.resolve()
    plan=validate(frozen)
    case=next(iter(plan["cases"]))
    bins,sdk=players.stage(path,args.reference.resolve(),args.candidate and args.candidate.resolve(),
                           frozen,plan,args.physx_builds)
    data=dict(players=bins,physx=sdk,caseSources={case:plan["inputs"][plan["cases"][case]["path"]]},
              args=dict(reverse=False),deployment="installed")
    players.installed(path,data,prepare=True)
    copied={k:v for k,v in data.items() if k!="deployment"}
    records=[]
    reference=None
    for rep in range(-1,args.rounds):
        order=1 if rep%2==0 else -1
        for mode in ("copied","installed")[::order]:
            for tag in "AC"[::order]:
                exe,_,_=players.activate(path,data if mode=="installed" else copied,case,tag,plan)
                start=time.perf_counter()
                with subprocess.Popen([exe,"--help"],cwd=path,stdout=subprocess.PIPE,stderr=subprocess.STDOUT) as proc:
                    output=proc.communicate(timeout=20)[0]
                    elapsed=time.perf_counter()-start
                    host=HostCapture(proc).result()
                    require(proc.returncode==0 and output and host["cycles"],"Failed to time --help")
                reference=reference or output
                require(output==reference,"Unexpected help text difference")
                records.append(dict(rep=rep,tag=tag,mode=mode,wall_ms=1000*elapsed,host=host))
    players.installed(path,data)
    players.check_staged(path,bins,sdk,plan)
    (path/"help.txt").write_bytes(reference)
    report=dict(exclude_from_trends=True,players=bins,sdk=sdk,command=["studio.exe","--help"],
                stdout=players.loads.sha(path/"help.txt"),runs=records)
    (path/"startup.json").write_text(json.dumps(report,indent=2,allow_nan=False),encoding="utf8")
    for mode in ("copied","installed"):
        for tag in "AC":
            rows=[r for r in records if r["tag"]==tag and r["mode"]==mode and r["rep"]>=0]
            print(mode,tag,len(rows),round(statistics.median(r["host"]["cycles"] for r in rows)/1e6,2),
                  "million cycles",round(statistics.median(r["wall_ms"] for r in rows),2),"ms")


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    players.add_arguments(parser)
    parser.add_argument("--rounds",type=int,default=10)
    run(parser.parse_args())
