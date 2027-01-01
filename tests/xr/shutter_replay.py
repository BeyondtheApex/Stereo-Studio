"""Verify a moving two-hand performance at every exposure sample, not only at display times."""
import argparse
import csv
import hashlib
import json
import subprocess
from pathlib import Path

ROOT=Path(__file__).resolve().parents[2]


def require(ok,message):
    if not ok:raise ValueError(message)


def rows(path):
    return [json.loads(line) for line in path.read_text(encoding="utf8").splitlines()]


def run(cmd,log):
    with log.open("xb") as f:
        result=subprocess.run(cmd,cwd=ROOT,stdout=f,stderr=subprocess.STDOUT,timeout=120)
    require(not result.returncode,f"command failed, see {log}")
    return log.read_text(encoding="utf-8",errors="replace")


def program(out,name,source,trace=None):
    path=out/f"{name}.ir.json"
    extra=["--asset",f"hands={trace}"] if trace else []
    run(["node","authoring/build.mjs",source,"--out",path,*extra],out/f"{name}-build.log")
    ir=json.loads(path.read_bytes())
    ir["sequence"]["shutter"]={"openSeconds":-1/60,"closeSeconds":1/60,"samples":4,"curve":"triangle"}
    # Compile the same public work twice and apply the same shutter to each IR.
    path.write_text(json.dumps(ir,ensure_ascii=False,separators=(",",":")),encoding="utf-8")
    return path


def take(engine,ir,folder,record=True,start=2.4):
    folder.mkdir()
    cmd=[engine,"--headless","--validate","--program",ir,"--time",str(start),"--size","320x192",
         "--fps","30","--frames","9","--rate","120","--sequence",folder/"images","--exact",
         "--capture",folder/"camera","--depth","--photo-hz","24","--metrics",folder/"metrics.csv",
         "--events",folder/"events.jsonl","--probes",folder/"probes.csv"]
    if record:cmd.extend(("--input-log",folder/"input.jsonl"))
    run(cmd,folder/"engine.log")
    return load_take(folder,record)


def load_take(folder,record=True):
    log=(folder/"engine.log").read_text(encoding="utf8",errors="replace")
    require("Vulkan errors=0 warnings=0" in log,f"validation error in {folder}")
    manifests=list((folder/"camera").glob("*/manifest.jsonl"))
    require(len(manifests)==1,f"camera manifest missing in {folder}")
    photos=rows(manifests[0])
    images=sorted((folder/"images").glob("*.png"))
    cameras=sorted(p for p in manifests[0].parent.rglob("*") if p.suffix in (".exr",".dng",".png"))
    require(len(images)==18 and len(photos)==7 and len(cameras)==35,f"incomplete images in {folder}")
    hashes=lambda files:[hashlib.sha256(p.read_bytes()).hexdigest() for p in files]
    with (folder/"metrics.csv").open(encoding="utf-8-sig",newline="") as f:metrics=list(csv.DictReader(f))
    return {"images":hashes(images),"photos":hashes(cameras),"metrics":metrics,
            "manifest":photos,"input":rows(folder/"input.jsonl") if record else []}


def audit(take):
    selected=[r for r in take["input"] if r["kind"] in ("input","sample_input")]
    require(len(selected)==len(take["metrics"]),"offscreen input samples missing")
    for i,(record,m) in enumerate(zip(selected,take["metrics"])):
        require(record["frame"]==int(m["frame"])==i and record["presentation"]==int(m["presentation"]),
                f"frame alignment at {i}")
        require((record["kind"]=="input")==bool(int(m["presented"])),f"presentation mismatch at {i}")
        require(record["tick"]==int(m["tick"]) and abs(record["transport"]-float(m["time_s"]))<2e-6,
                f"clock mismatch at {i}")
        for side in ("left","right"):
            require(record[side]["targeted"] and record[side]["owner"]=="replay",f"{side} not driven at {i}")
    taps=0
    for photo in take["manifest"]:
        anchor=selected[photo["frame"]]
        require(photo["timing"]["inputSeconds"]==anchor["right"]["timestamp"],"photo input timestamp changed")
        for tap in photo["shutter"]["taps"]:
            record=selected[tap["frame"]]
            require(record["transport"]==tap["seconds"] and record["tick"]==tap["tick"],"lost shutter tap")
            taps+=1
    return len(selected),taps


def differences(out,first,second):
    import OpenEXR
    import numpy as np
    pairs=[sorted((out/k/"camera").glob("*/*/linear.exr")) for k in (first,second)]
    require(len(pairs[0])==len(pairs[1])==7,"incomplete EXR controls")
    values=[]
    for a,b in zip(*pairs):
        x=OpenEXR.File(str(a)).channels()
        y=OpenEXR.File(str(b)).channels()
        def count(channel):
            p,q=x[channel].pixels,y[channel].pixels
            require(p.shape==q.shape and p.dtype==q.dtype,"channel layout differs")
            require(np.isfinite(p).all() and np.isfinite(q).all(),"nonfinite EXR pixels")
            bits=np.uint16 if p.itemsize==2 else np.uint32
            return int(np.count_nonzero(p.view(bits)!=q.view(bits)))
        values.append({"frame":a.parent.name,"rgba":count("RGBA"),"z":count("Z")})
    return values


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--engine",type=Path,required=True)
    p.add_argument("--decode",action="store_true",help="Check RGBA and depth with OpenEXR 3 and NumPy")
    p.add_argument("--out",type=Path,required=True,help="A new output directory for images and evidence")
    args=p.parse_args()
    engine=args.engine.resolve(strict=True)
    out=args.out.resolve()
    out.mkdir(parents=True,exist_ok=False)
    live=program(out,"live","creation/answer.ts")
    source=take(engine,live,out/"record")
    samples,taps=audit(source)
    trace=out/"record"/"input.jsonl"
    recorded=program(out,"replay","creation/recorded-answer.ts",trace)
    replay=take(engine,recorded,out/"play")
    require((samples,taps)==audit(replay),"missing samples on replay")
    require(source["input"]==replay["input"],"selected poses or original timestamps changed")
    for key in ("images","photos"):
        require(source[key]==replay[key],key+" differ on exact playback")
    # Negative control: a legacy display-only recording can match every PNG
    # while losing the poses between displays. Decode color externally when
    # OpenEXR is available; hashes also cover the clock metadata.
    old=out/"display.jsonl"
    old.write_bytes(b"".join(line for line in trace.read_bytes().splitlines(keepends=True)
                             if json.loads(line)["kind"]!="sample_input"))
    partial=program(out,"display","creation/recorded-answer.ts",old)
    missing=take(engine,partial,out/"legacy")
    require(source["images"]==missing["images"],"display-only replay failed on presentation grid")
    diffs=sum(x!=y for x,y in zip(source["photos"],missing["photos"]))
    require(diffs>0,"display-only control did not expose a lost sample")
    stats={"samples":samples,"taps":taps,"displays":9,"photos":7,"identicalPhotoFiles":len(source["photos"]),
           "identicalDisplayFiles":len(source["images"]),"displayOnlyPhotoFilesChanged":diffs,
           "inputBytes":trace.stat().st_size,"displayOnlyBytes":old.stat().st_size}
    if args.decode:
        stats["replayDelta"]=differences(out,"record","play")
        stats["displayOnlyDelta"]=differences(out,"record","legacy")
        require(not any(d["rgba"] or d["z"] for d in stats["replayDelta"]),"replayed pixels changed")
        require(all(d["rgba"] for d in stats["displayOnlyDelta"]),"display-only control kept all colors")
    (out/"result.json").write_text(json.dumps(stats,indent=2)+"\n",encoding="utf8")
    print(json.dumps(stats))


if __name__=="__main__":
    main()
