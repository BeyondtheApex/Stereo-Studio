"""Exercise two material formats with a shared PNG or byte-identical external files."""
import argparse
import csv
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import zlib

from asset_reload import ROOT, PERFORMANCE, w, watch, check_asset_tasks


def png(color, broken=False):
    def chunk(tag, data):
        return struct.pack(">I",len(data))+tag+data+struct.pack(">I",zlib.crc32(tag+data))
    header=struct.pack(">IIBBBBB",8,8,8,6,0,0,0)
    pixels=zlib.compress((b"\x00"+bytes(color)*8)*8,level=0)
    if broken:
        pixels=bytes(len(pixels))
    return (b"\x89PNG\r\n\x1a\n"+chunk(b"IHDR",header)+chunk(b"IDAT",pixels)+chunk(b"IEND",b""))


def fixture(folder,split):
    # Rebind a copy of the real source. Keep its BIN, accessors and draw ranges.
    ir=folder/"program.ir.json"
    shutil.copy2(PERFORMANCE,ir)
    rig=folder/w.read(ir)["skeleton"]["asset"]
    rig.parent.mkdir(parents=True,exist_ok=True)
    original=ROOT/"assets/characters/studio.glb"
    shutil.copy2(original.with_suffix(".face.json"),rig.with_suffix(".face.json"))
    raw=original.read_bytes()
    magic,version,length,n,kind=struct.unpack_from("<4sIII4s",raw)
    w.require(magic==b"glTF" and kind==b"JSON" and version==2 and length==len(raw),"Expected GLB 2")
    model=json.loads(raw[20:20+n])
    images=model.setdefault("images",[])
    textures=model.setdefault("textures",[])
    tex=len(textures)
    paths=("side.png","data.png") if split else ("side.png",)
    for uri in paths:
        textures.append(dict(source=len(images)))
        images.append(dict(uri=uri,mimeType="image/png"))
    w.require(model["materials"],"No material inputs")
    for material in model["materials"]:
        pbr=material.setdefault("pbrMetallicRoughness",{})
        pbr.update(baseColorTexture=dict(index=tex),metallicRoughnessTexture=dict(index=tex+1 if split else tex))
    encoded=json.dumps(model,separators=(",",":")).encode()
    encoded+=b" "*(-len(encoded)%4)
    rig.write_bytes(struct.pack("<4sIII4s",magic,version,length-n+len(encoded),len(encoded),kind)+
                    encoded+raw[20+n:])
    return ir,rig,rig.with_name("side.png")


def exercise(player,folder,workers,split):
    ir,rig,image=fixture(folder,split)
    first=(235,106,28,255)
    before,after=png(first),png((18,106,28,255))
    files=[image]
    if split:
        files.append(rig.with_name("data.png"))
        if split=="linear":
            files.reverse()
    for path in files:
        path.write_bytes(before)
    stable=w.sha(ir),w.sha(rig)
    # The split case includes two more file observations, including one rejection.
    frames=6144 if split else 4096
    table=folder/"metrics.csv"
    base=[str(player),"--program",str(ir),"--headless","--paused","--no-capture","--validate",
          "--workers",str(workers),"--size","448x252","--shadow","256","--fps","90","--rate","120"]
    if workers:
        base.append("--parallel-frame")
    command=[*base,"--frames",str(frames),"--watch","--metrics",str(table),"--shot",str(folder/"active.png")]
    attempts=[(files[0],png(first,True),"Texture decode failed"),(files[0],before,None),(files[0],after,None)]
    if split:
        # The other view still uses the old digest. Reject a bad candidate
        # while that generation is live, then replace only its last view.
        attempts.extend([(files[1],png(first,True),"Texture decode failed"),(files[1],after,None)])
    text,reports=watch(command,folder,attempts)
    w.require((w.sha(ir),w.sha(rig))==stable and all(p.read_bytes()==after for p in files),"Wrong replacement source")
    def records(prefix):
        return [dict(re.findall(r"(\w+)=([^ ]+)",line.strip()))
                for line in text.splitlines() if line.startswith(prefix)]
    check_asset_tasks(text,failures=("decode",)*len(files))
    costs=records("asset_load_ms=")
    stages=records("staging_image_bytes=")
    w.require(len(costs)==len(stages)==2+len(files) and len(reports)==1+len(files),"Unexpected publications")
    initial,same,*changes=costs
    w.require(int(initial["image_copies"])>=5 and initial["reused_images"]=="0" and
              0<int(initial["image_submits"])<int(initial["image_copies"]),"Missing or unbatched material formats")
    # The initially identical views need two device copies but one decode.
    w.require(int(initial["texture_bytes"])-int(stages[0]["staging_image_bytes"])>=8*8*4,
              "Decoded the shared PNG twice")
    w.require(same["image_submits"]==same["image_copies"]==same["texture_bytes"]==stages[1]["images"]=="0" and
              same["reused_images"]==initial["image_copies"],"Repeated upload of identical data")
    copies=1 if split else 2
    for changed,stage in zip(changes,stages[2:],strict=True):
        w.require(stage["images"]=="1" and int(stage["staging_image_bytes"])==8*8*4 and
                  int(changed["texture_bytes"])==copies*8*8*4 and int(changed["image_copies"])==copies and
                  changed["image_submits"]=="1" and int(changed["staging_peak_bytes"])==copies*8*8*4 and
                  int(changed["reused_images"])+copies==int(same["reused_images"]),"sRGB and linear images aliased")
    for load in costs[1:]:
        w.require(load["geometry_bytes"]==load["buffer_submits"]==load["buffer_copies"]=="0" and load["reused_stage"]=="1"
                  and int(load["reused_buffers"])>0, "Material-only edit rebuilt static geometry")
    cuts=[int(report["frame"]) for report in reports]
    with table.open(encoding="utf-8-sig",newline="") as f:
        rows=list(csv.DictReader(f))
    w.require(len(rows)==frames and 0<cuts[0] and cuts==sorted(set(cuts)) and cuts[-1]<frames-1,"Missing frames")
    for i,row in enumerate(rows):
        epoch=1+sum(n<=i for n in cuts)
        w.require(int(row["version"])==(epoch<<40|i) and row["presented"]=="1","Stale generation")

    def eyes(label):
        return [w.sha(folder/(label+suffix+".png")) for suffix in ("","-right")]
    def fresh(label):
        result=subprocess.run([*base,"--frames","1","--shot",str(folder/(label+".png"))],
                              cwd=ROOT,capture_output=True,timeout=60)
        w.require(result.returncode==0 and b"Vulkan errors=0 warnings=0" in result.stdout+result.stderr,
                  f"Fresh load failed {label}")
        return eyes(label)
    actual=eyes("active")
    w.require(actual==fresh("changed"),"Changed map differs from a fresh load")
    for path in files:
        path.write_bytes(before)
    old=fresh("before")
    w.require(all(a!=b for a,b in zip(old,actual)),"Edited map was invisible")
    data=dict(player=w.sha(player),frames=frames,workers=workers,split=split,cuts=cuts,costs=costs,stages=stages,
              images=dict(before=old,changed=actual))
    (folder/"summary.json").write_text(json.dumps(data,indent=2)+"\n",encoding="utf8")
    print("Rejected corrupt data, retained unchanged views and matched fresh stereo output.",split or "shared",cuts)


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--player",type=Path,required=True)
    p.add_argument("--output",type=Path)
    p.add_argument("--workers",type=int,default=4)
    p.add_argument("--split",choices=("color","linear"),help="Change each view independently in the selected order")
    args=p.parse_args()
    if args.output:
        args.output.mkdir(parents=True,exist_ok=False)
        exercise(args.player.resolve(),args.output.resolve(),args.workers,args.split)
    else:
        with tempfile.TemporaryDirectory(prefix="studio-texture-reload-") as tmp:
            exercise(args.player.resolve(),Path(tmp),args.workers,args.split)
