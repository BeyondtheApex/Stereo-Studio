"""Current leases and tasks survive failed activation and stop at a committed cut."""
import argparse
import json
import math
import os
from pathlib import Path
import re
import sys
import tempfile

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"integration"))
from control_ipc import Client,call,require,run


def check(player,node,path,visual=False):
    os.environ["STUDIO_TEST_REJECT"]="1"
    os.environ["STUDIO_TEST_SLOW"]="1"
    scene=path/"live.ir.json"
    entry="tests/runtime/VisualStartup.ts" if visual else "tests/runtime/startup.ts"
    call(node,"authoring/build.mjs","--out",scene,entry)
    proof=[]
    before=[]
    after=[]
    def exercise(channel,proc):
        with Client(channel,timeout=15) as c:
            def send(op,expected="applied",**params):
                reply=c.request(op,**params)
                require(reply["result"]==expected,(op,reply))
                proof.append(reply)
                return reply
            def until(condition):
                for _ in range(120):
                    r=send("status","snapshot")
                    status=r["status"]
                    if "sample" in status and condition(status):
                        return r["epoch"],status["sample"]
                raise AssertionError(("No acknowledgement",r,proc.poll()))
            def pose(epoch,x):
                ack=send("claim",epoch=epoch,source=source,ttlMs=7500)
                cmd=send("pose",epoch=epoch,source=source,ttlMs=7500,sampleUs=ack["clockUs"],
                         pose=dict(position=[x,1.2,.31],pressed=True))
                if visual:
                    _,shown=until(lambda s:s["sample"].get("right")==cmd["accepted"])
                    require("solved" not in shown,shown)
                else:
                    _,shown=until(lambda s:s["sample"].get("solved",{}).get("input")==cmd["accepted"])
                require(shown.get("right")==cmd["accepted"],shown)
                return cmd["accepted"],shown

            epoch,initial=until(lambda s:s["sample"]["tick"]>0)
            source,=[v["source"] for v in c.sources() if v["channel"]=="right" and v["writable"]]
            claim,active=pose(epoch,-.27)
            old=active["snapshot"]["world"]
            before.append(active)
            # Changing an authored key must take the full install path. The
            # last native system refuses exactly one activation of epoch 2.
            document=json.loads(scene.read_bytes())
            document["timeline"][0]["position"][0]+=.0125
            scene.write_text(json.dumps(document,allow_nan=False),encoding="utf-8")
            send("reload","queued",epoch=epoch)
            n,kept=until(lambda s:s["reloadFailed"]==1 and s["sample"]["tick"]>active["tick"])
            require(n==epoch and kept["snapshot"]["world"]==old and kept["right"]==claim and
                    ("solved" not in kept if visual else kept["solved"]["lastTick"]>active["solved"]["lastTick"]),
                    ("Damaged rollback",kept))
            before.append(kept)
            send("reload","queued",epoch=epoch)
            new,current=until(lambda s:s["reloadApplied"]==2 and s["sample"]["tick"]>0)
            require(new==epoch+1 and current["snapshot"]["world"]!=old and
                    "right" not in current and "solved" not in current,("Retained old lease",current))
            send("claim","stale",epoch=epoch,source=source,ttlMs=100)
            replacement,selected=pose(new,-.18)
            require(replacement["sequence"]>claim["sequence"],"Source id was replayed")
            after.append(selected)
            send("restart","queued",epoch=new)
            last,reset=until(lambda s:s["sample"]["snapshot"]["generation"]==new+1 and s["sample"]["tick"]>0)
            require(last==new+1 and reset["snapshot"]["world"] not in (old,current["snapshot"]["world"])
                    and "right" not in reset and "solved" not in reset,("Stale levels",reset))
            send("claim","stale",epoch=new,source=source,ttlMs=100)
            post,final=pose(last,-.18)
            require(post["sequence"]>replacement["sequence"],"Repeated post-restart sequence")
            after.append(final)

    frames,views,log=run(player,scene,path/"session",240,exercise,"--no-capture")
    (path/"replies.json").write_text(json.dumps(proof),encoding="utf-8")
    if visual:
        require("physics=inactive" in log and "physics steps=0 " in log,log)
    require("Native activation rejected by sample" in log and
            re.search(r"native systems=3 input=480 .*rejected=0 disabled=0 failed=0 ",log),log)
    for selected,raw in ((before,-.27),(after,-.18)):
        for sample in selected:
            i=sample["frame"]
            require(int(views[i]["epoch"])==sample["snapshot"]["generation"] and
                    int(frames[i]["tick"])==sample["tick"] and
                    math.isclose(float(frames[i]["target_x"]),(raw+.015625)*.75,abs_tol=1e-6),
                    ("Uncalibrated or crossed admission",i))
    require({int(row["epoch"]) for row in views}=={1,2,3} and
            set(re.findall(r"fixture generation=(\d+)",log))=={"1","2","3"},"Lost native generation")
    print("Rejected candidate preserved ownership. Successful reload and reset retired prior generations.",
          next(l for l in log.splitlines() if l.startswith("native systems=")))


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--player",required=True,type=Path)
    parser.add_argument("--node",default="node")
    parser.add_argument("--provider",choices=["MODULE","BUILTIN","NONE"],default="MODULE")
    parser.add_argument("--out",type=Path)
    args=parser.parse_args()
    if args.out:
        args.out.mkdir(parents=True)
        check(args.player.resolve(),args.node,args.out.resolve(),args.provider=="NONE")
    else:
        with tempfile.TemporaryDirectory(prefix="native-lifecycle-") as tmp:
            check(args.player.resolve(),args.node,Path(tmp),args.provider=="NONE")
