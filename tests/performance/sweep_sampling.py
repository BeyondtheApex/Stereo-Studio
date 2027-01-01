"""Compare temporal workgroup widths with fixed program data and every launch order."""
import argparse
import json
import os
from pathlib import Path
import shutil
import statistics as st
import subprocess
from sampling import observe, players, validate, require, read, sha, identity

ROOT = Path(__file__).resolve().parents[2]


def execute(args):
    folder = args.output.resolve()
    frozen = args.frozen.resolve()
    plan = validate(frozen)
    require(plan.get("sampling") and set(plan["cases"])=={"rigid","mixed"},"Use the frozen sampled pair")
    exe=args.player.resolve()
    package=players.player(exe)
    if not args.replay:
        folder.mkdir(parents=True)
        for name,digest in package.items():
            players.copy_checked(exe.parent/name,folder/"bin"/name,digest)
    exe=folder/"bin"/exe.name
    env={k:v for k,v in os.environ.items() if k not in ("STUDIO_GPU_TRACE","VK_LAYER_VALIDATE_SYNC","VK_INSTANCE_LAYERS")}
    for path,digest in plan["inputs"].items():
        if not args.replay:
            players.copy_checked(frozen/path,folder/path,digest)
        require(sha(folder/path)==digest, "Changed frozen assets")
    entries = {}
    contract = None
    for width in (32,64,128):
        settings = folder/f"settings-{width}.json"
        path = folder/f"source-{width}.ir.json"
        if not args.replay:
            settings.write_text(json.dumps(dict(rows=1,capacity=1,mode="default",sample="presented",threads=width)))
            subprocess.run([args.node,ROOT/"authoring/build.mjs",ROOT/"tests/compute/presentation.ts",
                           "--asset","settings="+str(settings),"--out",path],cwd=ROOT,check=True)
        source=read(path)
        contract=contract or source["contract"]
        require(contract==source["contract"], "Changed contract")
        entries[width]=source["presentation"]
        kernel=entries[width]["transform"]
        module=kernel["module"]
        require(kernel["threads"]==width and sha(folder/".studio"/"compute"/(module+".spv"))==module,
                "Invalid workgroup declaration or damaged module")
    shapes={identity({k:v for k,v in plan["transform"].items() if k not in ("module","threads")})
            for plan in entries.values()}
    require(len(shapes)==1, "Changed sampling settings")
    report = {}
    cfg=plan["settings"]
    for case, spec in plan["cases"].items():
        records=report[case]=[]
        program=folder/"active.ir.json"
        doc=read(folder/spec["path"])
        require("runtime" not in doc and "presentation" not in doc,"Unexpected launch request")
        doc["contract"]=contract
        args0=[exe,"--headless","--program",program,"--size",cfg["size"],"--fps",str(cfg["fps"]),
               "--rate",str(cfg["rate"]),"--workers","0","--prewarm","--prewarm-frames","--no-capture",*spec["flags"]]
        expected=None
        for width,entry in entries.items():
            verify=folder/f"{case}-proof-{width}"
            if not args.replay:
                doc["presentation"]=entry
                program.write_text(json.dumps(doc,separators=(",",":")),encoding="utf8")
                verify.mkdir()
                with (verify/"output.log").open("wb") as log:
                    subprocess.run(players.proof_command(verify,cfg,spec),cwd=folder,env=env,
                                   timeout=120,stdout=log,stderr=subprocess.STDOUT,check=True)
            witness=players.replay_stereo(verify,cfg,spec)
            expected=expected or witness
            require(witness==expected,"Width changed stereo outputs or fixed state")
        for rep, order in enumerate(((32,64,128),(128,64,32),(64,32,128),(128,32,64),(32,128,64),(64,128,32))):
            for width in order:
                run=folder/f"{case}-{rep}-{width}"
                table=run/"frame.csv"
                if not args.replay:
                    run.mkdir()
                    doc["presentation"]=entries[width]
                    program.write_text(json.dumps(doc,separators=(",",":")),encoding="utf8")
                    with (run/"output.log").open("wb") as log:
                        subprocess.run([*args0,"--profile","--frames",str(spec["frames"]),"--warmup",str(cfg["warmup"]),
                                        "--metrics",table],cwd=folder,env=env,timeout=120,stdout=log,stderr=subprocess.STDOUT,check=True)
                reportText=(run/"output.log").read_text(encoding="utf8",errors="replace")
                require("validation=0" in reportText and "Vulkan errors=0 warnings=0" in reportText, "Invalid performance pass")
                summary=observe(players.table(table,spec["frames"]),spec,cfg)
                require(not records or summary["state"]==records[0]["state"],"Width changed workload")
                records.append(dict(width=width,round=rep,table=sha(table),**summary))
                print(case,rep,width,summary["p95Us"],flush=True)
        for width in entries:
            x=[r for r in records if r["width"]==width]
            print(case,width,[round(st.median(r[k] for r in x),3) for k in ("medianUs","p95Us","p99Us")])
    require(players.player(exe)==package,"Changed player")
    result=dict(image=package,inputs=identity(plan),plans={str(k):v for k,v in entries.items()},results=report)
    path=folder/"result.json"
    if args.replay:
        require(result==read(path),"Changed workgroup sweep evidence")
    else:
        path.write_text(json.dumps(result,indent=2,allow_nan=False),encoding="utf8")


if __name__ == "__main__":
    p=argparse.ArgumentParser(description=__doc__)
    for name in ("player","frozen","output"):
        p.add_argument("--"+name,type=Path,required=True)
    p.add_argument("--node",default=shutil.which("node"))
    p.add_argument("--replay",action="store_true")
    execute(p.parse_args())
