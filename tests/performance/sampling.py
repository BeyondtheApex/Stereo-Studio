"""Isolate GPU sampling timestamps from the matched uninstrumented frame gate."""
import argparse
import json
import os
from pathlib import Path
import statistics as st
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2]/"tools"))
from bench import check_publication
from performance import players, trends
from workloads import identity, read, require, sha, validate


def observe(rows, cfg, settings):
    require(len(rows)==cfg["frames"], "Wrong frame count")
    timing = []
    stable = []
    fields = ("tick", "version", "presented", "sim_steps", "host_steps", "device_steps",
              "sim_display_low", "sim_display_high", "sim_display_tick", "sim_display_fraction",
              "sim_display_match", "sim_blend_output_bytes", "render_upload_bytes", "render_readback_bytes")
    for i, row in enumerate(rows):
        check_publication(i, row, rows[i-1] if i else None, settings["rate"])
        require(int(row["frame"])==i and row["presented"]=="1" and not int(row["render_readback_bytes"]),
                "Dropped frame or render readback")
        stable.append([row[k] for k in fields])
        if i>=settings["warmup"] and int(row["sim_display_low"]):
            timing.append(float(row["sim_blend_gpu_ms"])*1000)
    require(timing and min(timing)>=0 and max(timing)>0, "Missing display samples or GPU timestamps")
    return dict(state=identity(stable), count=len(timing), medianUs=st.median(timing),
                p95Us=trends.percentile(timing), p99Us=trends.percentile(timing,.99))


def audit(timed, frozen, out, replay, rounds, reverse):
    batch = read(timed)
    trends.read_batch(timed,frozen,batch["cpu"])
    plan = validate(frozen)
    require(plan.get("sampling") and not batch.get("physx") and batch["workload"]==identity(plan) and batch["protocol"]==3,
            "Expected matched sampled frame evidence")
    cases = batch["args"]["cases"]
    settings = plan["settings"]
    source = timed.parent/"players"
    if not replay:
        # Isolate diagnostics so the formal measurement remains immutable.
        out.mkdir(parents=True, exist_ok=False)
        for k in ("A","C"):
            players.copy_checked(source/(k+".exe"), out/"players"/(k+".exe"), batch["players"][k]["studio.exe"])
        for name,digest in batch["players"]["A"].items():
            if name!="studio.exe":
                players.copy_checked(timed.parent/"bin"/name, out/"bin"/name, digest)
        for name,digest in plan["inputs"].items():
            players.copy_checked(frozen/name, out/name, digest)
    players.check_staged(out, batch["players"], None, plan)
    records = []
    env = {k:v for k,v in os.environ.items() if k not in
           ("STUDIO_GPU_TRACE","VK_LAYER_VALIDATE_SYNC","VK_INSTANCE_LAYERS")}
    stats = {}
    for case,tag,rep in trends.schedule(cases,rounds,reverse=reverse):
        cfg = plan["cases"][case]
        root = out/f"{case}-{tag}-{rep:02d}"
        table,log = root/"frame.csv",root/"output.log"
        if not replay:
            root.mkdir()
            exe,program,_ = players.activate(out,batch,case,tag,plan)
            args = [exe,"--program",program,"--headless","--profile","--size",settings["size"],
                    "--fps",str(settings["fps"]),"--rate",str(settings["rate"]),"--workers","0",
                    "--warmup",str(settings["warmup"]),"--frames",str(cfg["frames"]),"--no-capture",
                    "--prewarm","--prewarm-frames",*cfg["flags"],"--metrics",table]
            with log.open("wb") as stream:
                subprocess.run(args,cwd=out,env=env,stdout=stream,stderr=subprocess.STDOUT,timeout=90,check=True)
        text = log.read_text(encoding="utf8",errors="replace")
        require("validation=0" in text and "Vulkan errors=0 warnings=0" in text,"Invalid GPU run")
        record = observe(players.table(table,cfg["frames"]),cfg,settings)
        records.append(dict(case=case,tag=tag,rep=rep,table=sha(table),log=sha(log),**record))
        print(root.name,record["count"],record["p95Us"],flush=True)
    for case in cases:
        selected = [r for r in records if r["case"]==case]
        require(len({r["state"] for r in selected})==1, "Changed endpoints, versions or traffic")
        values = {k:[r["p95Us"] for r in selected if r["tag"]==k] for k in "ABC"}
        a,b,c = (values[k] for k in "ABC")
        stats[case] = dict(activePerRun=selected[0]["count"],referenceUs=st.median(a),
                           candidateUs=st.median(c),pairedUs=st.median(x-y for x,y in zip(c,a)),
                           twinP95Us=trends.percentile([abs(x-y) for x,y in zip(a,b)]))
    result = dict(steady=sha(timed),workload=identity(plan),rounds=rounds,records=records,stats=stats)
    if reverse:
        result["reverse"] = True
    proof = out/"proof.json"
    if replay:
        require(result==read(proof), "Sampling diagnostic changed")
    else:
        proof.write_text(json.dumps(result,indent=2,allow_nan=False)+"\n",encoding="utf8")
    print(stats)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("timed","frozen","output"):
        parser.add_argument("--"+name,type=Path,required=True)
    parser.add_argument("--replay",action="store_true")
    parser.add_argument("--reverse",action="store_true")
    parser.add_argument("--rounds",type=int,default=4)
    args = parser.parse_args()
    audit(args.timed.resolve(),args.frozen.resolve(),args.output.resolve(),args.replay,args.rounds,args.reverse)
