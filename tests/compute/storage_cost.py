"""Measure inline and external initial words with identical live scalar edits."""
import argparse
import csv
import json
from pathlib import Path
import shutil

import constant_edits
from performance import distribution, digest
from playback import require


def inspect(folder, n, packed):
    summary = json.loads((folder/"summary.json").read_bytes())
    require(summary["paused"] and not summary["legacy"] and summary["packed"]==packed and
            summary["words"]==n and len(summary["cuts"])==8, "Unmatched constant edits")
    ir = folder/"live.ir.json"
    doc = json.loads(ir.read_bytes())
    seed = doc["compute"]["buffers"][0]
    files = {ir.name:digest(ir)}
    size = ir.stat().st_size
    if packed:
        ref = seed.pop("blob")
        file = folder/".studio/compute"/(ref["sha256"]+".bin")
        require(ref["wordCount"]==n and file.read_bytes()==bytes(4*n) and digest(file)==ref["sha256"],
                "Changed packed file")
        files[file.name] = ref["sha256"]
        size += file.stat().st_size
        # The fixture checks the entire initializer independently before play.
        seed["words"] = [0]*n
    require(len(seed["words"])==n and not any(seed["words"]), "Initial data changed")
    # Compare the logical program including all bindings. Avoid retaining the
    # million equivalent zeros in the report.
    del seed["words"]
    identity = dict(program=doc, eyes={})
    for step in doc["compute"]["steps"]:
        if step["op"]=="kernel":
            name = step["module"]+".spv"
            file = folder/".studio/compute"/name
            require(digest(file)==step["module"], "Changed compute code")
            files[name] = step["module"]
    for label in ("active","fresh","start"):
        for eye in ("","-right"):
            name = label+eye+".png"
            identity["eyes"][name] = digest(folder/name)
    table = folder/"frames.csv"
    with table.open(encoding="utf-8-sig",newline="") as f:
        rows = list(csv.DictReader(f))
    require(len(rows)==summary["frames"] and all(int(x["frame"])==i and x["presented"]=="1"
            and int(x["version"])==(1<<40|i) for i,x in enumerate(rows)), "Dropped or reset frames")
    cuts = summary["cuts"]
    require(cuts==sorted(set(cuts)) and [float(rows[i]["frame_ms"]) for i in cuts]==summary["edit_frames"],
            "Changed activation samples")
    identity.update(frames=len(rows), uploads=sum(int(x["render_upload_bytes"]) for x in rows),
                    draws=sum(int(x["draws"]) for x in rows))
    log = folder/"watch.log"
    device = next(line for line in log.read_text(encoding="utf8").splitlines() if line.startswith("device="))
    require("validation=0" in device, "Timing with validation layer")
    identity.update(device=device)
    values = dict(summary["timings"])
    values["reload_ms"] = [sum(parts) for parts in zip(*values.values(),strict=True)]
    values["frame_ms"] = summary["edit_frames"]
    record = dict(packed=packed, program_and_data_bytes=size, files=files, csv=digest(table), log=digest(log),
                  samples=values, cuts=cuts, over_90hz=sum(x>1000/90 for x in values["frame_ms"]))
    return identity, record


def measure(player, node, folder, n, rounds):
    path = folder/"summary.json"
    report = dict(player=digest(player), rounds=rounds, words=n, runs=[], results={})
    for i in range(rounds):
        for packed in ((False,True) if i%2==0 else (True,False)):
            label = f"{i}-"+("file" if packed else "inline")
            current = folder/label
            current.mkdir()
            require(digest(player)==report["player"], "Changed executable")
            constant_edits.exercise(player, node, current, False, True, n, packed)
            identity, run = inspect(current, n, packed)
            require(report.setdefault("identity",identity)==identity, "Changed program, eye, upload or draw count")
            report["runs"].append(dict(run, id=label))
    for packed in (False, True):
        runs = [r for r in report["runs"] if r["packed"]==packed]
        require(all(r["files"]==runs[0]["files"] for r in runs), "Changed files between rounds")
        samples = [r["samples"] for r in runs]
        name = "file" if packed else "inline"
        result = dict(bytes=runs[0]["program_and_data_bytes"], count=sum(len(s["commit_ms"]) for s in samples),
            over_90hz=sum(r["over_90hz"] for r in runs),
            times={k:distribution([x for s in samples for x in s[k]]) for k in samples[0]},
            medians={k:[distribution(s[k])["p50"] for s in samples] for k in samples[0]})
        report["results"][name]=result
        print(name, result["bytes"], result["times"]["reload_ms"], flush=True)
    path.write_text(json.dumps(report, indent=2)+"\n",encoding="utf8")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--player", type=Path, required=True)
    p.add_argument("--node", default=shutil.which("node"))
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--words", type=int, default=1048576)
    p.add_argument("--rounds", type=int, default=4)
    args = p.parse_args()
    require(args.words>=16384 and args.rounds>=2 and args.rounds%2==0, "Expected a packed seed and balanced pairs")
    args.output.mkdir(parents=True,exist_ok=False)
    measure(args.player.resolve(strict=True),args.node,args.output.resolve(),args.words,args.rounds)
