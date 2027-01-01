"""Matched hidden-window diagnostics. These intervals include validation and logging."""
import argparse
from pathlib import Path
import os
import statistics as st
import subprocess
import sys

from live import identity, players, quantile, read, require, save, sha, trends

sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from check_timeline import check_cold_window, host_rows, inspect_window


def package(exe):
    files=players.player(exe)
    for sub in ("authoring","assets","shaders"):
        for path in (exe.parent/sub).rglob("*"):
            if path.is_file():
                files[path.relative_to(exe.parent).as_posix()]=sha(path)
    require("authoring/studio.ir.json" in files,"Missing desktop input")
    return files


def measure(path,exe,*,prior_wsi=False):
    log=path/"driver.log"
    inputs=path/"input.jsonl"
    if exe:
        path.mkdir()
        env=dict(os.environ,STUDIO_SUBMISSION_TRACE="1",VK_LAYER_VALIDATE_SYNC="1")
        for key in ("VK_INSTANCE_LAYERS","STUDIO_GPU_TRACE","VK_LOADER_LAYERS_ENABLE"):
            env.pop(key,None)
        with log.open("wb") as stream:
            subprocess.run([exe,exe.parent,"--desktop",inputs],cwd=path,env=env,
                           stdout=stream,stderr=subprocess.STDOUT,timeout=80,check=True)
    output=log.read_text(encoding="utf8",errors="replace")
    require("desktop frames=17 steps=14 releases=6" in output,"Changed window workload")
    device,=[s for s in output.splitlines() if s.startswith("device=")]
    require("validation=1" in device,"Missing validation")
    def records(kind):
        return [r for _,r in host_rows(output,kind)]
    gfx=[r for r in records("gpu_submit") if r["source"]=="render"]
    require(len(gfx)==17 and all(r["result"]=="0" for r in gfx),"Lost graphics work")
    work=identity([device,sha(inputs),[[r[k] for k in ("version","slot","signals","waits")] for r in gfx]])
    check_cold_window(output)
    detail=inspect_window(output,prior=prior_wsi)
    drains=records("gpu_global")
    require(drains and all(r["result"]=="0" for r in drains),"Invalid device retirement")
    return dict(log=sha(log),inputs=sha(inputs),work=work,detail=detail,
                metrics=dict(acquireMs=detail["acquire_ns"]/1e6,presentMs=detail["present_ns"]/1e6,
                             lockMs=detail["lock_ns"]/1e6,drains=len(drains),
                             drainMs=sum(int(r["end_ns"])-int(r["locked_ns"]) for r in drains)/1e6))


def execute(args):
    out=args.out.resolve()
    result=out/"window.json"
    if args.replay:
        require(not (args.reference or args.candidate),"Replay reads archived traces")
        prior=read(result)
        packages=prior["packages"]
    else:
        require(args.reference and args.candidate,"Supply two frozen window test binaries")
        out.mkdir()
        programs=dict(A=args.reference.resolve(),B=args.reference.resolve(),C=args.candidate.resolve())
        packages={k:package(v) for k,v in programs.items()}
    players.check_components(packages,None)
    runs=[]
    for _,tag,index in trends.schedule(["window"],args.rounds,reverse=args.reverse):
        # Archived logs predate the presentation receipts. New runs
        # must always prove every reference, even when the log is damaged.
        legacy=args.replay and "fenceBatches" not in prior["runs"][len(runs)]["detail"]
        item=measure(out/f"{tag}-{index:02}",None if args.replay else programs[tag],prior_wsi=legacy)
        runs.append(dict(tag=tag,rep=index,**item))
    require(len({r["work"] for r in runs})==1,"Device, inputs or graphics work changed")
    summary={}
    for key in runs[0]["metrics"]:
        a,b,c=([r["metrics"][key] for r in runs if r["tag"]==tag] for tag in "ABC")
        pairs=list(zip(a,b,c,strict=True))
        summary[key]=dict(control=st.median(a),candidate=st.median(c),noise=quantile([abs(x-y) for x,y,z in pairs],95),
                          paired=st.median(z-x for x,y,z in pairs),twin=st.median(z-y for x,y,z in pairs),
                          belowBoth=sum(z<min(x,y) for x,y,z in pairs))
    report=dict(scope="validated-window-diagnostic",packages=packages,
                reverse=args.reverse,rounds=args.rounds,runs=runs,summary=summary)
    if args.replay:
        require(report==prior,"Window evidence changed")
    else:
        require(all(package(exe)==packages[k] for k,exe in programs.items()),"Binary changed during comparison")
        save(result,report)
    for key,scores in summary.items():
        print(key,scores)


if __name__=="__main__":
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--reference",type=Path)
    cli.add_argument("--candidate",type=Path)
    cli.add_argument("--out",type=Path,required=True)
    cli.add_argument("--rounds",type=int,default=8)
    cli.add_argument("--reverse",action="store_true")
    cli.add_argument("--replay",action="store_true")
    execute(cli.parse_args())
