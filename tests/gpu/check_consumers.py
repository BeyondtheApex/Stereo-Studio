"""An unsignalled physics point, an independent paused reader and a real epoch change."""
import argparse
import csv
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile


sys.path.insert(0,str(Path(__file__).resolve().parents[2]/"tools"))
from workloads import ROOT, read, scale_cast, spec


def actors(program, count):
    plan = read(program)
    if count > 1:
        template = read(ROOT / spec()["cases"]["cast"]["source"])
        plan["cast"] = scale_cast(template,count)["cast"]
    return plan


def check(native, root, program, route, out, workers, actor_count):
    result=subprocess.run([native,root,program,out,route,str(workers)],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,
                          encoding="utf-8",errors="replace",timeout=75)
    print(result.stdout)
    if result.returncode:
        raise SystemExit(result.returncode)
    out.mkdir(parents=True,exist_ok=True)
    (out/"runtime.log").write_text(result.stdout,encoding="utf8")
    if f"PASS consumers peer={int(route=='peer')} workers={workers} actors={actor_count} displays=84" not in result.stdout:
        raise ValueError("Wrong consumer exercise")
    expected={int(frame):(int(version),int(tick)) for frame,version,tick in
              re.findall(r"^sample frame=(\d+) version=(\d+) tick=(\d+)",result.stdout,re.M)}
    if sorted(expected)!=list(range(0,60,6)) or expected[30][1]!=2 or expected[36][1]!=0:
        raise ValueError("Incomplete source receipts")
    for cancelled in (6,12):
        del expected[cancelled]
    order=list(expected)
    with (out/"writer.csv").open(encoding="utf-8",newline="") as stream:
        rows=list(csv.DictReader(stream))
    manifest,=out.glob("*/manifest.jsonl")
    entries=[json.loads(line) for line in manifest.read_bytes().splitlines()]
    accounted=0
    states={}
    for row,entry in zip(rows,entries,strict=True):
        frame,count=int(row["frame"]),int(row["count"])
        status=row["status"]
        if (frame!=order[accounted] or int(row["index"])!=accounted or
                int(row["last_frame"])!=order[accounted+count-1] or
                (int(row["version"]),int(row["tick"]))!=expected[frame] or
                entry["frame"]!=frame or entry["version"]!=expected[frame][0] or entry["status"]!=status):
            raise ValueError(f"Lost, duplicate or reordered shutter {row}")
        if status=="written":
            snapshot=manifest.parent/entry["path"]
            record=json.loads((snapshot/"frame.json").read_bytes())
            if (count!=1 or record["version"]!=expected[frame][0] or
                    record["timing"]["physicsTick"]!=expected[frame][1] or
                    abs(record["timeSeconds"]-(frame%36)/90)>1e-7 or
                    any(not (snapshot/name).stat().st_size for name in record["files"])):
                raise ValueError(f"Changed immutable version {row}")
        elif status!="dropped" or int(row["bytes"]):
            raise ValueError(f"Unexpected output {row}")
        for key in order[accounted:accounted+count]:
            states[key]=status
        accounted+=count
    if accounted!=len(order) or states[18]!="dropped" or states[0]!="written" or states[30]!="written":
        raise ValueError(f"Wrong overflow or stale consumer {states}")


def execute(p, folder):
    folder.mkdir()
    for count in (1,4):
        scene=folder/f"{count}.ir.json"
        scene.write_text(json.dumps(actors(p.program,count)),encoding="utf8")
        for workers in (0,4):
            print("actors",count,"workers",workers,flush=True)
            check(p.native,p.root,scene,p.route,folder/f"actors-{count}-workers-{workers}",workers,count)


if __name__=="__main__":
    cli=argparse.ArgumentParser(description=__doc__)
    for key in ("native","root","program"):
        cli.add_argument(key,type=Path)
    cli.add_argument("route",choices=("shared","peer"))
    cli.add_argument("--out",type=Path)
    options=cli.parse_args()
    if options.out:
        execute(options,options.out.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="studio-live-consumers-") as temp:
            execute(options,Path(temp)/"runs")
