"""One controller take drives the graph, asynchronous feedback and three replay rates."""
import argparse
import csv
import math
import os
from pathlib import Path
import re
import sys
import tempfile

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"integration"))
from process_inputs import live, replay, require, rows


def verify(folder, replayed=False, slow=False):
    log=(folder/"player.log").read_text(encoding="utf8",errors="replace")
    def read(prefix):
        line,=[s for s in log.splitlines() if s.startswith(prefix+" ")]
        return {k:int(v) for k,v in re.findall(r"(\w+)=(\d+)\b",line)}
    summary=read("native")
    obs=read("fixture")
    events=rows(folder/"events.jsonl")
    trace=rows(folder/"input.jsonl")
    displays=[s for s in trace if s["kind"]=="input"]
    fixed=[s for s in trace if s["kind"]=="fixed_input"]
    require(summary["systems"]==3 and not (summary["failed"] or summary["rejected"] or summary["disabled"]),
            summary)
    require(summary["retired"]==summary["queued"]==summary["delivered"]==obs["observed"] and
            summary["due"]==summary["retired"]+summary["overflow"] and
            obs["events"]+summary["lost_events"]==len(events) and obs["replay"]==int(replayed) and
            0<summary["peak_slots"]<=4 and 0<summary["reserved_bytes"]<256*1024,
            ("Unaccounted consumer",summary,obs))
    if slow:
        require(summary["peak_work_ns"]>=100_000_000 and summary["overflow"]>0 and
                summary["peak_slots"]==4 and summary["delivered"]<summary["due"],
                ("Delivery worker never reached backpressure",summary))
    else:
        require(not summary["overflow"] and obs["periodic"]+summary["skipped"]==
                1+int((displays[-1]["transport"]+1e-8)*15) and obs["commands"]==sum(v["commands"] for v in events)
                and obs["solved"]>0,("Mismatched event and periodic receipts",obs,summary))
    if replayed:
        require(summary["input"]==summary["changed"]==0,"Applied native transform again during replay")
    else:
        with (folder/"frames.csv").open(encoding="utf8") as f:
            metrics=list(csv.DictReader(f))
        require(len(displays)==len(metrics)==225 and len(fixed)>200 and
                summary["input"]==2*len(displays) and summary["changed"]>0,summary)
        for row in metrics:
            require(int(row["job_native.calibrate_end_ns"])<=int(row["job_native.reach_start_ns"])<=
                    int(row["job_native.reach_end_ns"])<=int(row["job_acquire_start_ns"]) and
                    row["job_native.calibrate_parts"]==row["job_native.reach_parts"]=="1",
                    "Unordered input tasks")
        for samples in (fixed,displays):
            hand=next(i["right"] for i in samples if i["right"].get("input",{}).get("sequence")==1)
            require(math.isclose(hand["position"][0],(-.27+.015625)*.75,abs_tol=1e-6) and
                    hand["weight"]==.875 and hand["rotation"]==[0,0,0,1] and hand["grip"],hand)
    print(folder.name,"slow",slow,"input edits",summary["changed"],"events",obs["events"],
          "commands",obs["commands"],"observed",obs["observed"],"overflow",summary["overflow"],
          "peak queue ns",summary["peak_queue_ns"])


def check(player,node,root):
    os.environ.pop("STUDIO_TEST_SLOW",None)
    fixed,events,_=live(player,node,root)
    verify(root/"record")
    replay(player,node,root,fixed,events)
    for hz in (15,120,240):
        verify(root/f"replayed-{hz}",replayed=True)
    slow=root/"slow"
    slow.mkdir()
    os.environ["STUDIO_TEST_SLOW"]="1"
    live(player,node,slow)
    verify(slow/"record",slow=True)


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--player",type=Path,required=True)
    parser.add_argument("--node",default="node")
    parser.add_argument("--out",type=Path)
    args=parser.parse_args()
    if args.out:
        args.out.mkdir(parents=True)
        check(args.player.resolve(),args.node,args.out.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="native-play-") as folder:
            check(args.player.resolve(),args.node,Path(folder))
