"""Exact CPU references for logical images, device views, blits and readback."""
import argparse
import copy
import csv
import json
import os
import re
from pathlib import Path
import shutil
import struct
import tempfile

from playback import ROOT, SCENES, TESTS, require, run, words


def check_arrays(out):
    expected = [(i*53+17)*3 + (24 if i>=45 else 0) for i in range(90)]
    layer = expected[45:]
    require(words(out,"range")==expected and words(out,"single")==layer, "Wrong mip or layer")
    combined = [3*a + 5*b + 7*b + 1000 for a,b in zip(expected[:45],layer)]
    require(words(out,"items")==combined, "Overlapping sampled array and layer disagree")
    ref = [0]*(13*8)
    for y in range(3):
        for x in range(6):
            ref[(y+3)*13+x+5] = layer[(y+1)*9+x+2]
    require(words(out,"merged")==ref, "Rectangle or preserved background changed")
    require(words(out,"crop")==[ref[y*13+x] for y in range(2,7) for x in range(4,13)],
            "Readback shape or origin mismatch")
    require(words(out,"large")==[layer[(y//2)*9+x//2] for y in range(10) for x in range(18)],
            "Nearest-neighbor blit mismatch")


def check_color(out):
    def packed(name, fmt, values):
        expected = b"".join(struct.pack("<"+fmt,*v) for v in values)
        require((out/(name+".bin")).read_bytes()==expected, "Texel mismatch in "+name)
    pixels = [(x%2, y%2, 1, 1) for y in range(3) for x in range(7)]
    packed("signedInput","i",[(n,) for n in range(-10,11)])
    packed("mono","f",[(n/8,) for n in range(-10,11)])
    packed("linear","ffff",pixels)
    packed("halfImage","eeee",pixels)
    packed("converted","BBBB",[[c*255 for c in p] for p in pixels])
    packed("resolved","I",[(0,)]*21)
    # Bilinear filtering at pixel centers with edge clamping.
    def stripe(i, limit):
        x = min(limit-1,max(0,(i+.5)/2-.5))
        a, t = int(x), x-int(x)
        return 1-t if a%2 else t
    packed("resampled","eeee",[(stripe(x,7),stripe(y,3),1,1) for y in range(6) for x in range(14)])


def stereo(player,node,out):
    def draw(name, program, frames, *flags, reject=None):
        dest=out/(name+".png")
        trace=run(player,"--program",program,"--headless","--validate","--frames",frames,
                  "--size","448x252","--shadow",256,"--fps",90,"--rate",120,"--no-capture",
                  "--shot",dest,*flags,env={**os.environ,"STUDIO_GPU_TRACE":"1"},reject=reject)
        (out/(name+".log")).write_text(trace,encoding="utf8")
        if reject:
            require(not dest.exists(),"Invalid image program rendered a frame")
            return
        require(trace.count("submissions=1 draws=")==frames and "Vulkan errors=0 warnings=0" in trace,trace)
        memory=re.findall(r"gpu_geometry frame=\d+ uploads=(\d+) peak_bytes=\d+ readback_bytes=(\d+)",trace)
        require(len(memory)==frames and [int(a) for a,b in memory]==[4]+[0]*(frames-1) and
                all(b=="0" for a,b in memory),"Unexpected host transfers")
        return dest.read_bytes(),(out/(name+"-right.png")).read_bytes()
    base,program=out/"triangle.ir.json",out/"image_scene.ir.json"
    for fixture,path in [("geometry",base),("image_scene",program)]:
        run(node,ROOT/"authoring/build.mjs",SCENES/(fixture+".ts"),"--out",path)
    reference=draw("ssbo",base,9)
    saved=out/"saved"/"image.ir.json"
    require(draw("texture",program,9,"--prewarm-frames","--save-program",saved)==reference,
            "Persistent texture was primed, reset or advanced per eye")
    require(draw("reloaded",saved,9)==reference,"Texture program changed across save/load")
    require(all(a!=b for a,b in zip(draw("early",program,1),reference)),"Inactive texture clock")
    missing=json.loads(program.read_bytes())
    missing["compute"]["images"][0].pop("words")
    bad=out/"no_initial.ir.json"
    bad.write_text(json.dumps(missing),encoding="utf8")
    draw("missing_seed",bad,4,reject="read before initialization")
    print("Persistent texture -> transient SSBO -> indexed stereo matched direct counter",flush=True)


def exercise(player,node,out):
    tool = node,ROOT/"authoring/build.mjs"
    docs = {}
    for name, check, upload, read in [("images", check_arrays,360,2036), ("texels",check_color,0,1512)]:
        path,table,data = out/(name+".ir.json"),out/(name+".csv"),out/name
        run(*tool, TESTS/(name+".ts"),"--out",path)
        run(*tool,"--verify",path)
        docs[name]=json.loads(path.read_bytes())
        cmd = player,"--program",path,"--headless","--validate","--frames",9
        log=run(*cmd,"--profile","--metrics",table,"--readback",data)
        (out/(name+".log")).write_text(log,encoding="utf8")
        require("Vulkan errors=0 warnings=0" in log and "submissions=9" in log and "validation=1" in log,log)
        check(data)
        with table.open("r",encoding="utf-8-sig",newline="") as f:
            rows=list(csv.DictReader(f))
        require(len(rows)==9 and all(int(r["upload_bytes"])==upload for r in rows), "Repeated image upload")
        require(all(int(r["readback_bytes"])==0 for r in rows[:-1]) and int(rows[-1]["readback_bytes"])==read,
                "Unexpected exported range or extra host transfers")
        require(int(rows[-1]["cache_hits"])>=4 and all(float(r["gpu_ms"])>0 for r in rows), "Missed execution")
        scaled,resolved,views = (180,0,10) if name=="images" else (84,21,15)
        require(all(int(r["blit_pixels"])==scaled*(i+1) and int(r["resolve_pixels"])==resolved*(i+1)
                    for i,r in enumerate(rows)), "Wrong blit or resolve accounting")
        require(all(int(r["image_views"])==views and r["view_hits"]==rows[2]["view_hits"] for r in rows[2:]),
                "Unexpected view allocation after warmup")
        no_host=run(*cmd)
        require("readback_bytes=0" in no_host.split() and "submissions=9" in no_host and
                "Vulkan errors=0 warnings=0" in no_host, no_host)
        print(name,"exact CPU reference, 3 slots, 9 frames, with and without host readback",flush=True)

    def reject(name, expected, change, offline=None, document="images"):
        data=copy.deepcopy(docs[document])
        p=data["compute"]
        change(p,p["images"],p["steps"])
        sink=out/("bad_"+name)
        path=sink.with_suffix(".ir.json")
        path.write_text(json.dumps(data),encoding="utf8")
        if offline:
            run(*tool,"--verify",path,reject=offline)
        text=run(player,"--program",path,"--headless","--validate","--frames",3,"--readback",sink,reject=expected)
        (out/(name+"-rejected.log")).write_text(text,encoding="utf8")
        require(not list(sink.glob("*.bin")), "Rejected data reached host")

    reject("mip","image view",lambda p,i,s:s[0]["ports"][1]["image"].update(mip=3),"image view")
    reject("layers","image view",lambda p,i,s:s[0]["ports"][1]["image"].update(layers=4294967295),"image view")
    reject("width","rectangle",lambda p,i,s:s[3]["source"]["pixels"].update(width=4294967295),"rectangle")
    reject("array","array mismatch",lambda p,i,s:s[0]["ports"][0]["image"].update(layers=1))
    reject("format","format mismatch",lambda p,i,s:i[0].update(format="r32-sint"))
    reject("access","access mismatch",lambda p,i,s:s[5]["ports"][0].update(access="update"))
    reject("ambiguous","exactly one",lambda p,i,s:s[5]["ports"][0].update(region=s[5]["ports"][1]["region"]),
           "extract expected a single source for inputLayer")
    reject("aliasWrite","overlapping declarations",
           lambda p,i,s:s[0]["ports"][0].update(image=copy.deepcopy(s[0]["ports"][1]["image"])))
    reject("overlap","Duplicate resource",lambda p,i,s:i[3].update(name="result"),"Duplicate resource")
    reject("seed","base mip",lambda p,i,s:i[0]["words"].pop(),"base mip")
    reject("partial","read before initialization",lambda p,i,s:s.pop(2))
    reject("unwritten","read before initialization",lambda p,i,s:p["readbacks"][0]["image"]["view"].update(firstLayer=0))
    reject("missing","one readback",lambda p,i,s:p["readbacks"][0].pop("image"),"readback source")
    reject("filter","filter",lambda p,i,s:s[4].update(mode="linear"),"filter")
    reject("sample","sample count",lambda p,i,s:i[6].update(samples=1),"sample count","texels")
    reject("color","color",lambda p,i,s:i[5].update(color="data"),"color","texels")
    print("16 invalid declarations, incompatible modules and uninitialized subresources rejected",flush=True)
    stereo(player,node,out)


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--player",type=Path,required=True)
    p.add_argument("--node",default=shutil.which("node"))
    p.add_argument("--output",type=Path)
    args=p.parse_args()
    if args.output:
        args.output.mkdir(parents=True,exist_ok=False)
        exercise(args.player.resolve(),args.node,args.output.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="compute-images-") as tmp:
            exercise(args.player.resolve(),args.node,Path(tmp))
