"""Changing only the static geometry must publish the newly uploaded generation."""
import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

from asset_reload import ROOT, PERFORMANCE, w, watch, check_asset_tasks


def exercise(player, folder):
    source=PERFORMANCE
    data=w.read(source)
    ir=folder/"program.ir.json"
    shutil.copy2(source,ir)
    for name in ("studio.glb","studio.face.json"):
        dst=folder/"assets/characters"/name
        dst.parent.mkdir(parents=True,exist_ok=True)
        shutil.copy2(ROOT/"assets/characters"/name,dst)
    # Geometry and the baked vertex attributes change. Physics, materials
    # on the actor, the camera, and the paused clock stay the same.
    for instance in data["world"]["instances"]:
        instance["paint"]["rgb"]=[.68,.07,.11]
    edit=json.dumps(data,ensure_ascii=False,separators=(",",":")).encode()
    launch=[str(player),"--program",str(ir),"--headless","--paused","--no-capture","--validate",
            "--workers","4","--parallel-frame","--size","448x252","--shadow","256","--fps","90","--rate","120"]
    def snapshot(name):
        return [w.sha(folder/(name+suffix+".png")) for suffix in ("","-right")]
    def fresh(label):
        result=subprocess.run([*launch,"--frames","1","--shot",str(folder/(label+".png"))],
                              cwd=ROOT,capture_output=True,timeout=60)
        w.require(result.returncode==0 and b"Vulkan errors=0 warnings=0" in result.stdout+result.stderr,
                  f"Fresh stage failed {label}")
        return snapshot(label)
    before=fresh("before")
    command=[*launch,"--frames","2048","--watch","--shot",str(folder/"active.png")]
    text,reports=watch(command,folder,[(ir,edit,None)],preserve_metadata=False)
    check_asset_tasks(text)
    costs=[dict(re.findall(r"(\w+)=([^ ]+)",line.strip())) for line in text.splitlines()
           if line.startswith("asset_load_ms=")]
    w.require(len(costs)==2 and len(reports)==1,"Missing stage replacement")
    change=costs[1]
    w.require(change["reused_stage"]=="0" and change["image_copies"]==change["image_submits"]=="0"
              and change["buffer_copies"]=="2" and change["buffer_submits"]=="1","Unexpected stage uploads")
    active=snapshot("active")
    after=fresh("after")
    w.require(all(a!=b for a,b in zip(before,after)),"No visible stage change")
    proof=dict(player=w.sha(player),before=before,active=active,after=after,costs=costs,reports=reports)
    (folder/"stage.json").write_text(json.dumps(proof,indent=2),encoding="utf8")
    w.require(active==after,"New geometry uploaded but old stage still displayed")
    print("Hot stage matches fresh geometry in every view",reports[0]["frame"])


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--player",type=Path,required=True)
    parser.add_argument("--output",type=Path)
    args=parser.parse_args()
    if args.output:
        args.output.mkdir(parents=True,exist_ok=False)
        exercise(args.player.resolve(),args.output.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="studio-stage-") as tmp:
            exercise(args.player.resolve(),Path(tmp))
