"""Regression for one GPU state update shared by shadows, eyes and a second camera."""
import argparse
import copy
import csv
import json
import hashlib
import struct
import os
from pathlib import Path
import re
import shutil
import tempfile
from playback import ROOT, SCENES, require, run


def exercise(player, node, folder):
    tool = (node, ROOT/"authoring/build.mjs")
    program = folder/"geometry.ir.json"
    run(*tool, "--out", program, SCENES/"geometry.ts")
    spec = json.loads(program.read_bytes())
    mode = folder/"case.txt"
    mode.write_text("extra", encoding="utf8")
    views = folder/"views.ir.json"
    run(*tool, "--out", views, "--asset", "case="+str(mode), ROOT/"tests/gpu/Views.ts")
    extra = json.loads(views.read_bytes())["outputs"]

    def render(name, desc, *flags, path=None, reject=None):
        if path is None:
            path = folder/(name+".ir.json")
            path.write_text(json.dumps(desc), encoding="utf8")
        shot = folder/(name+".png")
        table = folder/(name+".csv")
        count = 5
        log = run(player, "--program", path, "--headless", "--validate", "--fps", 90, "--rate", 120,
                  "--frames", count, "--size", "384x216", "--shadow", 256, "--no-capture",
                  "--shot", shot, "--metrics", table, *flags, reject=reject,
                  env={**os.environ, "STUDIO_GPU_TRACE":"1"})
        (folder/(name+".log")).write_text(log,encoding="utf8")
        if reject:
            require(not shot.exists(), "Invalid geometry submitted")
            return
        require("Vulkan errors=0 warnings=0" in log, log)
        with table.open(encoding="utf8") as f:
            rows = list(csv.DictReader(f))
        require(len(rows) == count, log)
        declared = bool(desc.get("compute"))
        records = re.findall(r"gpu_geometry frame=(\d+) uploads=(\d+) peak_bytes=(\d+) readback_bytes=(\d+)",log)
        require(len(records)==(count if declared else 0), log)
        require(all(int(item[3])==0 for item in records), "Unrequested geometry readback")
        require(log.count("submissions=1 draws=")==count, "Extra submissions")
        if declared:
            require(all(float(r["user_compute_ms"]) >= 0 for r in rows), "Missing geometry timestamps")
            require(any(float(r["user_compute_ms"]) > 0 for r in rows), "Geometry work never ran")
            require(all(int(item[1])==0 for item in records[1:]), "Unexpected repeated upload")
        return shot.read_bytes(), (folder/(name+"-right.png")).read_bytes()

    saved = folder/"portable"/"scene.ir.json"
    indexed = render("indexed",spec,"--save-program",saved,"--prewarm-frames")
    base = copy.deepcopy(spec)
    base.pop("compute")
    empty = render("base",base)
    require(indexed[0]!=empty[0] and indexed[1]!=empty[1] and indexed[0]!=indexed[1],
            "Generated geometry was invisible or images were not stereo")
    require(render("reloaded",spec,path=saved)==indexed,"Saved program did not replay")
    check = copy.deepcopy(spec)
    check["compute"]["steps"][0]["params"][0]=5
    require(render("ticks",check)==indexed,"Priming or consumers advanced persistent state")
    check["compute"]["steps"][0]["params"][0]=8
    require(render("moved",check)!=indexed,"Tick counter was not consumed by the vertex generator")
    check = copy.deepcopy(spec)
    check["outputs"]=extra
    check.pop("views",None)
    require(render("three",check)==indexed,"Additional view changed the stereo image")
    text=(folder/"three.log").read_text(encoding="utf8")
    require("views=3 batches=2 submissions=1" in text, "Missing independent third logical camera")

    direct = copy.deepcopy(spec)
    plan = direct["compute"]
    draw = plan["draws"][0]
    draw.pop("indirect")
    plan["buffers"].pop()
    source = copy.deepcopy(plan["buffers"][2])
    source.update(name="staticOrder",life="static",words=[0,1,2])
    plan["buffers"].append(source)
    draw["indices"]["resource"]="staticOrder"
    require(render("indexed_direct",direct)==indexed,"Indexed direct and indirect differ")
    # Static indices with a file backing must receive the same bounds check.
    # Use the raw IR to test even a tiny file below the compiler's threshold.
    external=copy.deepcopy(direct)
    data=external["compute"]["buffers"][-1]
    data.pop("words")
    def external_indices(last):
        encoded=struct.pack("<3I",0,1,last)
        key=hashlib.sha256(encoded).hexdigest()
        (folder/".studio/compute"/(key+".bin")).write_bytes(encoded)
        data.update(blob=dict(sha256=key,wordCount=3))
        return key
    key=external_indices(2)
    moved=folder/"portableIndex"/"index.ir.json"
    require(render("file_index",external,"--save-program",moved)==indexed,"Word-backed index mismatch")
    require((moved.parent/".studio/compute"/(key+".bin")).read_bytes()==struct.pack("<3I",0,1,2),
            "Saved index data is missing or damaged")
    run(*tool,"--verify",moved)
    require(render("moved_index",external,path=moved)==indexed,"Saved index replay mismatch")
    external_indices(3)
    render("bad_file_index",external,reject="direct index out of range")
    run(*tool,"--verify",folder/"bad_file_index.ir.json",reject="index out of range")
    source["words"][-1]=3
    render("index_error",direct,reject="direct index out of range")
    draw.pop("indices")
    plan["buffers"].pop()
    require(render("direct",direct)==indexed,"Direct triangle stream differs")
    plan["buffers"][1]["fields"][0]["name"]="wrong"
    render("layout_error",direct,reject="vertex field|field name")

    arrays = copy.deepcopy(spec)
    plan=arrays["compute"]
    plan["draws"][0].pop("indices")
    plan["draws"][0]["indirect"]["source"]["bytes"]=16
    for b in plan["buffers"][3:]:
        b["kind"]="draw"
    require(render("arrays",arrays)==indexed,"DrawIndirect and DrawIndexedIndirect differ")
    for name,step,word,value in [("zero",0,1,0),("too_many",0,1,4),("overflow",0,1,2**32-1),
                                  ("bad_index",1,0,3),("index_wrap",1,0,2**32-1)]:
        fault=copy.deepcopy(spec)
        fault["compute"]["steps"][step]["params"][word]=value
        require(render(name,fault)==empty,"Unsafe draw was not suppressed: "+name)
    print("Native stereo, third view, persistent ticks, direct/indexed/indirect, saved replay and rejected GPU draws passed")


def main():
    p=argparse.ArgumentParser()
    p.add_argument("--node",default=shutil.which("node"))
    p.add_argument("--player",type=Path,required=True)
    p.add_argument("--output",type=Path)
    args=p.parse_args()
    if args.output:
        args.output.mkdir(parents=True,exist_ok=True)
        exercise(args.player.resolve(),args.node,args.output.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="geometry-") as folder:
            exercise(args.player.resolve(),args.node,Path(folder))


if __name__=="__main__":
    main()
