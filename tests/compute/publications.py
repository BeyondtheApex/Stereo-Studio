"""Registered raw state and the uploaded palette feed one authored GPU node."""
from __future__ import annotations
import argparse
import copy
import csv
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import tempfile

from physical import reference
from playback import ROOT, TESTS, require, run


def exercise(player, node, folder):
    env=dict(os.environ, STUDIO_GPU_TRACE="1", VK_LAYER_VALIDATE_SYNC="1")
    def build(name, publication, count):
        options=folder/(name+".json")
        options.write_text(json.dumps(dict(rows=count,capacity=count,sample="current",published=publication)))
        doc=folder/(name+".ir.json")
        run(node,ROOT/"authoring/build.mjs",TESTS/"physical.ts","--out",doc,
            "--asset","settings="+str(options))
        run(node,ROOT/"authoring/build.mjs","--verify",doc)
        return json.loads(doc.read_bytes())

    def play(label, spec, *, frames=11, reject=None):
        path=folder/label
        path.mkdir()
        doc=folder/(label+".ir.json")
        doc.write_text(json.dumps(spec),encoding="utf8")
        log=run(player,"--headless","--program",doc,"--validate","--fps",90,"--rate",120,
                "--size","768x432","--shadow",256,"--frames",frames,"--no-capture","--prewarm-frames",
                "--metrics",path/"frame.csv","--sequence",path/"layers",env=env,reject=reject)
        (path/"output.log").write_text(log,encoding="utf8")
        if reject:
            require(not list(path.rglob("*.png")) and "gpu_outputs frame=" not in log,
                    "A rejected port reached a display")
            return
        require("Vulkan errors=0 warnings=0" in log and log.count("submissions=1 draws=")==frames,log)
        with (path/"frame.csv").open(encoding="utf-8-sig") as f:
            samples=list(csv.DictReader(f))
        require(len(samples)==frames and all(r["presented"]=="1" for r in samples),log)
        photos={p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in (path/"layers").glob("*.png")}
        require(len(photos)==2*frames,"Lost a stereo layer")
        if frames>1 and "compute" in spec:
            records=re.findall(r"gpu_geometry frame=\d+ uploads=(\d+) peak_bytes=\d+ readback_bytes=(\d+) copied_bytes=(\d+)",log)
            require(records==[("0","0","0")]*frames,"Unexpected transfer for a registered port")
        return photos,samples,log

    for count in (1,65):
        label=str(count)
        spec=build("published"+label,True,count)
        control=build("baseline"+label,False,count)
        a,u,la=play("plain"+label,control)
        b,v,lb=play("inputs"+label,spec)
        bad=[k for k in a if a[k]!=b[k]]
        require(not bad,f"Published input changed {count} rows at {bad}")
        fields=("frame","version","tick","draws","actors","sim_steps","render_upload_bytes","render_readback_bytes")
        require([[x[k] for k in fields] for x in u]==[[x[k] for k in fields] for x in v],"Changed transport")
        def resources(log):
            return re.findall(r"gpu_schedule frame=\d+ prime=0 tasks=(\d+) resources=(\d+)",log)
        require(len(resources(la))==len(v) and resources(la)==resources(lb),"Extra task or duplicated import")
        expected,_,_=play("reference"+label,reference(spec,count,count),frames=1)
        empty,_,_=play("empty"+label,{k:v for k,v in spec.items() if k!="compute"},frames=1)
        require(all(b[k]==expected[k]!=empty[k] for k in expected),"Missing or incorrect geometry")
        print(count,"rows",len(b),"matching layers. Graph shape and transfers unchanged",flush=True)

    for label,pattern,mutate in (
        ("inactive","required physics channel is disabled",
         lambda p:p["publication"].update(source="physics.fluid",format="position.inverseMass.v1")),
        ("inactive_previous","required physics channel is disabled",
         lambda p:p["publication"].update(source="physics.deformable.previousOrCurrent",format="position.inverseMass.v1")),
        ("unknown","Unknown publication",lambda p:p["publication"].update(source="absent.rig")),
        ("format","Wrong record format",lambda p:p["publication"].update(format="skin.mat4x4f.v2")),
        ("write","read.only registered publication",lambda p:p.update(access="write")),
        ("conflict","exactly one storage source",lambda p:p.update(region=dict(resource="vertices", offset=0, bytes=64))),
        ("reflect","binding name mismatch",lambda p:p.update(name="otherMatrices")),
    ):
        bad=copy.deepcopy(spec)
        mutate(bad["compute"]["steps"][1]["ports"][2])
        play("reject_"+label,bad,reject=pattern)
    print("Disabled current/history, missing source, format drift, writes, ambiguous inputs and reflection mismatch rejected")


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--node",default=shutil.which("node"))
    parser.add_argument("--player",type=Path,required=True)
    parser.add_argument("--output",type=Path)
    args=parser.parse_args()
    if args.output:
        args.output.mkdir(parents=True,exist_ok=False)
        exercise(args.player.resolve(),args.node,args.output.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="published-") as folder:
            exercise(args.player.resolve(),args.node,Path(folder))
