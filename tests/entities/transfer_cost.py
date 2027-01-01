"""Pair cold starts and repeated actor recalibration on the frozen cast workload."""
import argparse
import csv
import json
import math
from pathlib import Path
import re
import shutil
import statistics

from asset_reload import copy_cast, watch, w
from activation_cost import assets, distribution

EDITS = 6
FRAMES = 6144


def read_csv(path):
    with path.open(encoding="utf-8-sig", newline="") as source:
        yield from csv.DictReader(source)


def sample(player, base, workload, folder, *, case="cast", frame_count=FRAMES, size="448x252",
           shadow=256, capture=None, validate=False, timeout=100, env=None, actor_log=True, edit_delay_ms=0):
    folder.mkdir()
    # This workload writes only a face profile. Share immutable meshes, never
    # the modified file or the program under observation.
    source = copy_cast(base, workload, folder, case, link_geometry=True)
    people = workload["cases"][case]["roles"]
    ir = folder/"program.ir.json"
    shutil.copy2(source, ir)
    skeleton = folder/w.read(ir)["skeleton"]["asset"]
    face = skeleton.with_suffix(".face.json")
    initial = face.read_bytes()
    edited = initial.replace(b"1.50419", b"1.52419")
    w.require(edited != initial, "Unexpected calibration")
    attempts = [(face, edited if i % 2 == 0 else initial, None) for i in range(EDITS)]
    frames, actors = folder/"frames.csv", folder/"actors.csv"
    command = [str(player), "--program", str(ir), "--watch", "--headless", "--paused",
               "--no-capture", "--frames", str(frame_count), "--size", size, "--shadow", str(shadow),
               "--fps", "90", "--rate", "120", "--workers", "4", "--parallel-frame",
               "--metrics", str(frames)]
    if actor_log:
        command.extend(("--actors",str(actors)))
    command.extend(("--shot",str(folder/"active.png")))
    if validate:
        command.append("--validate")
    text, reports = watch(command, folder, attempts, finished=capture, timeout=timeout, env=env,
                          edit_delay_ms=edit_delay_ms)

    def records(prefix):
        return [dict(re.findall(r"(\w+)=([^ ]+)",line.strip()))
                for line in text.splitlines() if line.startswith(prefix)]
    def header(prefix):
        return next(line.strip() for line in text.splitlines() if line.startswith(prefix))
    device = header("device=")
    w.require(f"validation={int(validate)}" in device and "physics=inactive" in header("start extent="),
              "Unexpected measurement mode")
    stages = records("staging_image_bytes=")
    costs = records("asset_load_ms=")
    worlds = records("entity_world=")
    sizes = records("avatar_vertices=")
    w.require(len(costs)==len(stages)==len(worlds)==len(sizes)==EDITS+1, "Lost loading records")
    w.require(all((s["actors"], s["imports"], s["reused"], s["import_background"])==(str(people),"1","1","1")
                  for s in worlds[1:]), "Changed actor workload")
    w.require(face.read_bytes()==initial and w.sha(ir)==w.sha(source), "Unrestored input")
    cuts = [int(r["frame"]) for r in reports]
    w.require(len(cuts)==EDITS and cuts==sorted(set(cuts)) and 0<cuts[0]<cuts[-1]<frame_count-1, "Missing edits")
    rows = list(read_csv(frames))
    w.require(len(rows)==frame_count, "Unexpected frame count")
    epoch = 1
    for i, row in enumerate(rows):
        if i in cuts:
            epoch += 1
        w.require(int(row["frame"])==i and int(row["version"])==(epoch<<40|i)
                  and row["presented"]=="1" and row["tick"]=="0", f"Frame or world changed at {i}")

    # Independent observation of the changed calibration and its recovery.
    poses = None
    if actor_log:
        poses = [[] for _ in range(EDITS+1)]
        activations = {frame:i for i, frame in enumerate([0,*cuts])}
        count = 0
        for row in read_csv(actors):
            index = activations.get(int(row["frame"]))
            count += 1
            if index is not None:
                poses[index].append([row["name"],*[float(row["eyes_"+axis]) for axis in "xyz"]])
        w.require(count==people*frame_count and all(len(p)==people and p==poses[i%2] and p[0][0]=="$lead"
                  for i,p in enumerate(poses)), "Missing, drifting or stale poses")
        w.require(math.dist(poses[0][0][1:], poses[1][0][1:])>.001 and poses[0][1:]==poses[1][1:],
                  "Calibration not applied or the other actor changed")
    else:
        w.require(not actors.exists(), "Unexpected actor log in owner-only control")

    totals = {key:sum(int(row[key]) for row in rows) for key in
              ("draws","render_upload_bytes","render_readback_bytes","sim_steps")}
    identity = dict(device=device, start=header("start extent="), raster=header("raster_samples="),
                    program=w.sha(ir), sizes=sizes, poses=poses, totals=totals,
                    eyes=[w.sha(folder/name) for name in ("active.png","active-right.png")])
    values = {key:[float(r[key]) for r in reports] for key in
              ("read_ms","queue_ms","decode_ms","stage_ms","dispatch_ms","commit_ms")}
    values["reload_ms"] = [sum(parts) for parts in zip(*values.values(), strict=True)]
    for name in ("frame_ms","gpu_ms","submit_ms","wait_ms"):
        values[name] = [float(rows[n][name]) for n in cuts]
    for key in costs[0]:
        values[key] = [float(r[key]) for r in costs[1:]]
    values["decode_bytes"] = [int(r["staging_image_bytes"]) for r in stages[1:]]
    times = [float(row["frame_ms"]) for row in rows]
    record = dict(cuts=cuts, samples=values, start=costs[0], import_start_ms=float(worlds[0]["prepare_assets_ms"]),
                  worlds=worlds, stages=stages, activations=reports,
                  frames=distribution(times), late=sum(t>1000/90 for t in times),
                  gpu=distribution([float(row["gpu_ms"]) for row in rows]),
                  files={p.name:w.sha(p) for p in (frames,folder/"playback.log")})
    if actor_log:
        record["files"][actors.name] = w.sha(actors)
    return identity,record


def measure(before, after, base, folder, pairs):
    w.require(pairs>=2 and not pairs%2, "Balanced run order required")
    workload = w.validate(base)
    players = dict(before=before, after=after)
    binaries = {key:w.sha(p) for key,p in players.items()}
    common = assets(before)
    w.require(common==assets(after), "Player dependencies differ")
    report = dict(binaries=binaries, common=common, inputs=w.sha(base/"workload.json"),
                  pairs=pairs, frames=FRAMES, edits=EDITS, runs=[], results={})
    for i in range(pairs):
        for key in (("before","after") if i%2==0 else ("after","before")):
            player = players[key]
            w.require(w.sha(player)==binaries[key], "Player changed")
            identity, record = sample(player, base, workload, folder/(str(i)+"-"+key))
            old = report.setdefault("identity", identity)
            different = [name for name,value in identity.items() if old.get(name)!=value]
            w.require(not different, f"Changed workload or output {different}")
            record.update(side=key, pair=i)
            report["runs"].append(record)
            print(i,key,distribution(record["samples"]["commit_ms"]),flush=True)
    for side in players:
        runs = [r for r in report["runs"] if r["side"]==side]
        keys = runs[0]["samples"]
        times = {k:distribution([v for r in runs for v in r["samples"][k]]) for k in keys}
        medians = {k:[statistics.median(r["samples"][k]) for r in runs] for k in keys}
        report["results"][side] = dict(times=times, medians=medians, late=sum(r["late"] for r in runs),
            cold={k:distribution([float(r["start"][k]) for r in runs]) for k in runs[0]["start"]},
            cold_import=distribution([r["import_start_ms"] for r in runs]))
    a,b = (report["results"][side]["medians"] for side in players)
    report["paired_deltas"] = {k:[y-x for x,y in zip(a[k],b[k],strict=True)] for k in a}
    w.require(w.validate(base)==workload and all(w.sha(p)==binaries[s] and assets(p)==common
                                               for s,p in players.items()), "Replaced input or player")
    (folder/"summary.json").write_text(json.dumps(report,indent=2)+"\n",encoding="utf8")


if __name__=="__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("before", "after", "inputs", "output"):
        parser.add_argument("--"+option,type=Path,required=True)
    parser.add_argument("--rounds",type=int,default=6)
    args = parser.parse_args()
    args.output.mkdir(parents=True,exist_ok=False)
    measure(args.before.resolve(),args.after.resolve(),args.inputs.resolve(),args.output.resolve(),args.rounds)
