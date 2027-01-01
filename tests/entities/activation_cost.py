"""Pair identical in-place edits across two frozen players including asset admission."""
import argparse
import contextlib
import csv
import json
from pathlib import Path
import shutil
import statistics
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/compute"))
from constant_edits import exercise
from performance import distribution, digest
from playback import require
from storage_cost import inspect


def assets(player):
    root = player.parent
    sources = [*root.glob("*.dll"), *(root / "spv").rglob("*.spv")]
    for name in ("studio.glb", "studio.face.json"):
        local = root / "assets/characters" / name
        require(local.is_file() and local.stat().st_size > 0, "Missing actor " + name)
        sources.append(local)
    return {f.relative_to(root).as_posix(): digest(f) for f in sorted(sources)}


def measure(players, node, path, rounds):
    binary = {name: digest(player) for name, player in players.items()}
    shared = assets(players["before"])
    require(shared == assets(players["after"]), "Different libraries, shaders or actors")
    records = []
    report = dict(rounds=rounds, binaries=binary, shared=shared, runs=records, results={})
    for i in range(rounds):
        for side in (("before", "after") if i%2==0 else ("after", "before")):
            player = players[side]
            require(binary[side] == digest(player), "Changed player")
            out = path / (str(i) + "-" + side)
            out.mkdir()
            with (out/"trace.txt").open("w", encoding="utf8") as log, contextlib.redirect_stdout(log):
                exercise(player, node, out, False, True)
            identity, record = inspect(out, 1, False)
            require(identity == report.setdefault("identity",identity),
                    "Changed program, actor, eye, upload, draw count or device")
            if records:
                require(record["files"] == records[0]["files"], "Different IR or kernel")
            with (out/"frames.csv").open(encoding="utf-8-sig",newline="") as f:
                times = [float(row["frame_ms"]) for row in csv.DictReader(f)]
            record.update(side=side, pair=i, all_frames=distribution(times),
                          over_period_frames=sum(t>1000/90 for t in times))
            records.append(record)
            print(i, side, distribution(record["samples"]["stage_ms"]), flush=True)
    require(all(digest(p) == binary[name] and assets(p)==shared for name,p in players.items()),
            "Changed package during measurement")
    for side in players:
        runs = [r for r in records if r["side"]==side]
        keys = runs[0]["samples"]
        samples = {k:[t for r in runs for t in r["samples"][k]] for k in keys}
        require(all(len(xs)==8*rounds for xs in samples.values()), "Missing edits")
        medians = {k:[statistics.median(r["samples"][k]) for r in runs] for k in keys}
        report["results"][side] = dict(count=8*rounds, times={k:distribution(xs) for k,xs in samples.items()},
            over_90hz=sum(r["over_90hz"] for r in runs), medians=medians)
    a, b = (report["results"][side]["medians"] for side in ("before","after"))
    report["paired_deltas"] = {k:[y-x for x,y in zip(a[k],b[k],strict=True)] for k in a}
    (path/"summary.json").write_text(json.dumps(report,indent=2)+"\n",encoding="utf8")


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--before", type=Path, required=True)
    parser.add_argument("--after", type=Path, required=True)
    parser.add_argument("--node",default=shutil.which("node"))
    parser.add_argument("--output",type=Path,required=True)
    parser.add_argument("--rounds",type=int,default=6)
    args=parser.parse_args()
    require(args.rounds>=2 and args.rounds%2==0, "Balanced pairs required")
    args.output.mkdir(parents=True,exist_ok=False)
    measure(dict(before=args.before.resolve(),after=args.after.resolve()),args.node,args.output.resolve(),args.rounds)
