"""Compare stable visibility indices, bit masks, status and draw counts to box intervals."""
import argparse
import copy
import csv
import json
from pathlib import Path
import shutil
import tempfile

from playback import ROOT, TESTS, require, run, words


def cases():
    def make(data, capacity=None, centers=(-.5,.5), **kwargs):
        return dict(spheres=data,centers=centers,capacity=capacity or max(1,len(data)),**kwargs)
    boundary = [(-1.5,0,.5,0),(.25,0,.5,0),(1.75,0,.5,.25),(4,0,.5,0)]
    yield make([])
    yield make(boundary,3)
    yield make(boundary,2)
    yield make(boundary,2,radius=0)
    yield make([(0,0,.5,-1)])
    yield make([(0,0,.5,-1)],radius=.25)
    yield make([(1,0,0,0),(0,0,.5,0)],centers=[0])
    yield make([(1,0,0,0),(0,0,.5,0)],centers=[0]*32)
    yield make([(4,0,0,0),(0,2,.5,0),(0,0,-.25,.125)])
    for n in [63,64,65,129,8193]:
        yield make([((j%37-18)/8,(j%11-5)/4,(j%7-2)/4,(j%5)/8) for j in range(n)],
                   centers=[-1,-.25,.25,.75,2])
    yield make([(0,0,.5,.125)]*129)
    yield make([(0,0,.5,.125)]*129,128)
    yield make(boundary,zeroPlane=True)
    yield make([(0,0,.5,0),(0,0,.5,-1),(0,0,.5,0)],1)
    yield make(boundary,133)


def expected(case):
    items=[]
    masks=[0]*max(1,len(case["spheres"]))
    flags=4 if case.get("zeroPlane") else 0
    for i,(x,y,z,r) in enumerate(case["spheres"]):
        r=case.get("radius",r)
        if r<0:
            flags |= 2
            continue
        mask=sum(1 << eye for eye,center in enumerate(case["centers"])
                 if abs(x-center)<=1+r and abs(y)<=1+r and -r<=z<=1+r)
        if case.get("zeroPlane"):
            continue
        masks[i]=mask
        if mask:
            items.extend([i,mask])
    if len(items)>2*case["capacity"]:
        flags |= 1
    if flags:
        items=[]
    return flags,masks,len(items)//2,items+[0]*(case["capacity"]*2-len(items))


def exercise(player,node,out):
    trials=list(cases())
    source=out/"cases.json"
    source.write_text(json.dumps(trials),encoding="utf8")
    path=out/"cull.ir.json"
    data=out/"result"
    table=out/"frames.csv"
    run(node,ROOT/"authoring/build.mjs",TESTS/"visibility.ts","--asset","cases="+str(source),"--out",path)
    run(node,ROOT/"authoring/build.mjs","--verify",path)
    flags=("--headless","--validate","--frames",7)
    log=run(player,"--program",path,*flags,"--metrics",table,"--readback",data)
    (out/"cull.log").write_text(log,encoding="utf8")
    require("Vulkan errors=0 warnings=0" in log and "submissions=7" in log,log)
    for i,trial in enumerate(trials):
        prefix="case"+str(i)
        state,masks,count,visible=expected(trial)
        command=words(data,prefix+"Command")
        require(words(data,prefix+"Status")==[state],f"Wrong status in {i}")
        require(words(data,prefix+"Mask")==masks,f"Wrong individual masks in {i}")
        require(command==[6,count,2,0],f"Wrong command in {i}: {command}")
        require(words(data,prefix+"List")==visible,f"Wrong stable list in {i}")
    with table.open(encoding="utf-8-sig",newline="") as f:
        rows=list(csv.DictReader(f))
    require(len(rows)==7 and len({r["upload_bytes"] for r in rows})==1 and
            all(r["readback_bytes"]=="0" for r in rows[:-1]), "Repeated seed upload or unexpected readback")
    other=run(player,"--program",path,*flags)
    require("readback_bytes=0" in other.split() and "Vulkan errors=0 warnings=0" in other,other)
    base=json.loads(path.read_bytes())
    # A raw buffer or native producer may contain invalid float bit patterns
    # even when offline literal validation rejected them. Check the device path.
    corrupted=copy.deepcopy(base)
    for name,word in [("case1Data",0x7fc00001),("case2Frusta",0x7f800000)]:
        source=next(b for b in corrupted["compute"]["buffers"] if b["name"]==name)
        source["words"][0]=word
    damaged=out/"damaged.ir.json"
    damaged.write_text(json.dumps(corrupted),encoding="utf8")
    diagnostic=out/"invalid"
    result=run(player,"--program",damaged,*flags,"--readback",diagnostic)
    require("Vulkan errors=0 warnings=0" in result,result)
    for i,flag in [(1,2),(2,4)]:
        key="case"+str(i)
        require(words(diagnostic,key+"Status")==[flag], "Missed nonfinite data in "+key)
        require(words(diagnostic,key+"Command")==[6,0,2,0] and
                words(diagnostic,key+"List")==[0]*(trials[i]["capacity"]*2),"Nonfinite data used by draw")
    for name,msg,change in [
        ("truncated","visibility buffer",lambda p:p["steps"][1]["spheres"].update(bytes=48)),
        ("views","visibility buffer|frusta",lambda p:p["steps"][1]["planes"].update(bytes=112)),
        ("overlap","overlapping visibility",lambda p:p["steps"][0].update(status=p["steps"][0]["masks"])),
        ("vertex","visibility draw capacity",lambda p:p["steps"][1].update(firstVertex=4294967295)),
        ("scalar","visibility buffer",lambda p:p["buffers"][0]["fields"][0].update(scalar="uint")),
    ]:
        invalid=copy.deepcopy(base)
        change(invalid["compute"])
        bad=out/(name+".ir.json")
        bad.write_text(json.dumps(invalid),encoding="utf8")
        run(player,"--program",bad,*flags,reject=msg)
    print(len(trials),"visibility cases, 2 nonfinite device inputs and 5 rejection controls passed")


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
        with tempfile.TemporaryDirectory(prefix="visibility-") as tmp:
            exercise(args.player.resolve(),args.node,Path(tmp))
