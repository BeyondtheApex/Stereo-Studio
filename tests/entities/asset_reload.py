"""Asset-only edits. Same path, size and modification time. Never rewrite the IR."""
import argparse
import csv
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[2]
PERFORMANCE = Path(os.environ.get("STUDIO_TEST_PERFORMANCE", ROOT / "authoring/performance.ir.json"))
sys.path.insert(0, str(ROOT/"tools"))
import workloads as w


def watch(command, folder, attempts, *, preserve_metadata=True, finished=None, timeout=100, env=None, edit_delay_ms=0):
    def edit(n):
        file, data, _ = attempts[n]
        old = file.stat()
        temp = file.with_suffix(".staging")
        temp.write_bytes(data)
        # Dependency tests require indistinguishable metadata. Program edits
        # need a distinct timestamp even when successive writes are very close.
        stamp = old.st_mtime_ns if preserve_metadata else old.st_mtime_ns+1_000_000_000
        os.utime(temp, ns=(old.st_atime_ns,stamp))
        temp.replace(file)
        if preserve_metadata:
            w.require(file.stat().st_size==old.st_size and file.stat().st_mtime_ns==old.st_mtime_ns,
                      "Edit changed metadata under test")
        else:
            w.require(file.stat().st_mtime_ns!=old.st_mtime_ns,"Program edit kept original timestamp")

    log, completed, reports = folder/"playback.log", 0, []
    with log.open("w",encoding="utf8") as trace, subprocess.Popen(
            command,cwd=ROOT,env=env,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,
            text=True,encoding="utf8",errors="replace") as child:
        watchdog = threading.Timer(timeout,child.kill)
        watchdog.start()
        try:
            for line in child.stdout:
                trace.write(line)
                if line.startswith("start extent="):
                    if edit_delay_ms:
                        # Delay the external edit only. The player continues recording
                        # from frame zero, including all cold-start samples.
                        time.sleep(edit_delay_ms / 1000)
                    edit(0)
                if not line.startswith(("Kept previous program.", "reload=")):
                    continue
                w.require(completed<len(attempts), "Duplicate reload")
                failure = attempts[completed][2]
                if failure:
                    w.require(line.startswith("Kept previous program.") and failure in line, line)
                else:
                    w.require(line.startswith("reload="), line)
                    report = dict(re.findall(r"(\w+)=([^ ]+)",line.strip()))
                    w.require(int(report["reload"])==completed+1 and int(report["epoch"])==len(reports)+2,
                              "Wrong applied generation")
                    reports.append(report)
                completed+=1
                if completed < len(attempts):
                    edit(completed)
            w.require(child.wait()==0,"Player error")
            if finished is not None:
                finished(child)
        finally:
            watchdog.cancel()
            if child.poll() is None:
                child.kill()
                child.wait()

    text=log.read_text(encoding="utf8")
    w.require(completed==len(attempts) and "Vulkan errors=0 warnings=0" in text,
              "Missed asset-only edit or validation failure")
    return text, reports


def check_asset_tasks(text, *, failures=()):
    """Tie the actual owner publications to the work admitted for each load."""
    groups, pending, rejected = [], {}, []
    def records(name):
        return [dict(re.findall(r"(\w+)=([^ ]+)", line.strip()))
                for line in text.splitlines() if line.startswith(name+"=")]
    for item in records("asset_task"):
        name = item["asset_task"]
        w.require(name not in pending, "Repeated asset job")
        ready, start, end, parts, mask = (int(item[k]) for k in
                                           ("ready_ns","start_ns","end_ns","parts","mask"))
        w.require(0 <= ready <= start <= end and 0 < mask.bit_count() <= parts, "Invalid asset job time or worker")
        if name != "upload":
            w.require(ready == 0 and item["result"] in ("ok","failed"), "Invalid asset preparation")
            pending[name] = item
            continue
        latest = max((int(p["end_ns"]) for p in pending.values()), default=0)
        w.require(ready == latest and mask == parts == 1, "Unordered asset upload or wrong device thread")
        failed = [k for k, p in pending.items() if p["result"] == "failed"]
        if failed:
            w.require(item["result"] == "skipped", "Published despite failed preparation")
            rejected.extend(failed)
        else:
            w.require(item["result"] == "ok", "Asset upload failed")
            groups.append(set(pending))
        pending = {}
    w.require(not pending and tuple(rejected) == failures, "Incomplete or unexpected asset job failure")
    costs, stages = records("asset_load_ms"), records("staging_image_bytes")
    w.require(len(costs) == len(stages) == len(groups) > 0, "Asset work did not match publications")
    for group, cost, stage in zip(groups, costs, stages):
        expected = set()
        if int(stage["images"]):
            expected.add("decode")
        if not int(cost["reused_stage"]):
            expected.add("stage")
        w.require(group == expected, f"Expected {expected} for this candidate, got {group}")


def copy_cast(base, data, folder, name="cast", *, link_geometry=False):
    case = data["cases"][name]
    source = base / case["path"]
    revision = w.shader_revision(w.spec(), data["cases"])
    for relative, file in w.shader_files(source, w.read(source), case, archive=name.split("-")[0] in revision).items():
        target = folder / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(file, target)
    for name in case["assets"]:
        target = folder / name
        target.parent.mkdir(parents=True, exist_ok=True)
        if link_geometry and target.suffix == ".glb":
            try:
                target.hardlink_to(base / name)
                continue
            except OSError:
                pass  # Different filesystems need a separate copy.
        shutil.copy2(base/name, target)
    return source


def execute(player, base, folder, workers, foreground, check_buffers):
    if base:
        data = w.validate(base)
        source = copy_cast(base, data, folder)
        count = 2
    else:
        source = PERFORMANCE
        count = 1
        for name in ("studio.glb", "studio.face.json"):
            target = folder / "assets/characters" / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT/"assets/characters"/name, target)
    ir = folder/"program.ir.json"
    shutil.copy2(source,ir)
    identity = w.sha(ir),ir.stat().st_mtime_ns
    model = folder/w.read(ir)["skeleton"]["asset"]
    face = model.with_suffix(".face.json")
    rig, profile = model.read_bytes(), face.read_bytes()
    alternate = profile.replace(b"1.50419", b"1.52419")
    w.require(alternate != profile, "Unexpected profile calibration")
    attempts = [
        (model,b"!"+rig[1:],"cannot parse glTF"),
        (model,rig,None),
        (face,b"!"+profile[1:],"parse error"),
        (face,alternate,None),
        (face,profile,None),
    ]

    metrics, actors = folder/"frames.csv", folder/"actors.csv"
    frames = 4096
    command = [str(player), "--program", str(ir), "--headless", "--watch", "--validate",
               "--no-capture", "--workers", str(workers), "--frames", str(frames),
               "--size", "448x252", "--shadow", "256", "--fps", "90", "--rate", "120",
               "--metrics", str(metrics), "--actors", str(actors)]
    if workers:
        command.append("--parallel-frame")
    if foreground:
        command.append("--foreground-assets")
    text, reports=watch(command, folder, attempts)
    w.require(identity==(w.sha(ir),ir.stat().st_mtime_ns),"IR touched during playback")
    installs=[dict(re.findall(r"(\w+)=([^ ]+)",line.strip())) for line in text.splitlines()
              if line.startswith("entity_world=")]
    w.require(len(installs)==4 and len({i["entity_world"] for i in installs})==4,"Stale or extra world")
    for i in installs[1:]:
        w.require((int(i["imports"]),int(i["reused"]))==(1,count-1),"Unrelated actor reimported")
        w.require(int(i["import_background"])==int(not foreground),"Wrong build thread")
    if check_buffers:
        check_asset_tasks(text)
        loads=[dict(re.findall(r"(\w+)=([^ ]+)",line.strip())) for line in text.splitlines()
               if line.startswith("asset_load_ms=")]
        w.require(len(loads)==4,"Missing asset load records")
        initial,same,changed,restored=loads
        for r in loads[1:]:
            w.require(r["reused_stage"]=="1" and r["image_submits"]==r["texture_bytes"]=="0" and
                      r["reused_images"]==initial["image_copies"] and r["image_copies"]=="0", "Rebuilt unchanged stage or textures")
        w.require(same["geometry_bytes"]==same["buffer_submits"]==same["buffer_copies"]=="0" and int(same["reused_buffers"])>0,
                  "Restored model uploaded duplicate geometry")
        for r in (changed,restored):
            w.require(0<int(r["geometry_bytes"])<int(same["reused_geometry_bytes"]) and
                      0<int(r["buffer_submits"])<=int(r["buffer_copies"]) and
                      int(r["buffer_copies"])+int(r["reused_buffers"])==int(same["reused_buffers"]),
                      "Lost geometry update or uploaded unrelated ranges")
        w.require(int(restored["geometry_bytes"])+int(restored["reused_geometry_bytes"])==
                  int(same["reused_geometry_bytes"]), "Geometry accounting changed after restoration")
    cuts=[int(report["frame"]) for report in reports]
    with metrics.open(encoding="utf-8-sig",newline="") as f:
        rows=list(csv.DictReader(f))
    w.require(len(rows)==frames and 0<cuts[0]<cuts[1]<cuts[2]<frames-1,"Invalid edit sequence")
    epoch, start=1,0
    for i,row in enumerate(rows):
        if i in cuts:
            epoch+=1
            start=i
        w.require(int(row["frame"])==i and int(row["tick"])==(i-start)*120//90 and
                  int(row["version"])==(epoch<<40|i) and row["presented"]=="1", f"Clock drift at {i}")
    with actors.open(encoding="utf-8-sig",newline="") as f:
        lead=[row for row in csv.DictReader(f) if row["name"]=="$lead"]
    w.require(len(lead)==frames,"Missing actor observations")
    def eye(i):
        return [float(lead[i]["eyes_"+axis]) for axis in "xyz"]
    centers=[eye(i) for i in (0,*cuts)]
    w.require(centers[0]==centers[1]==centers[3],"Initial pose failed to return")
    w.require(math.dist(centers[1],centers[2])>.001,"Ignored changed expression profile")
    if base:
        w.require(w.validate(base)==data,"Frozen input changed")
    summary=dict(player=w.sha(player),source=identity[0],frames=frames,installs=installs,
                 reports=reports,centers=centers,workers=workers,foreground=foreground)
    (folder/"summary.json").write_text(json.dumps(summary,indent=2)+"\n",encoding="utf8")
    print("Same-size, same-time replacements. Two rejections, three publications.",cuts,centers)


if __name__ == "__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--player",type=Path,required=True)
    parser.add_argument("--inputs",type=Path)
    parser.add_argument("--output",type=Path)
    parser.add_argument("--workers",type=int,default=4)
    parser.add_argument("--foreground",action="store_true")
    parser.add_argument("--check-buffers",action="store_true")
    args=parser.parse_args()
    def run(folder):
        execute(args.player.resolve(),args.inputs.resolve() if args.inputs else None,
                folder.resolve(),args.workers,args.foreground,args.check_buffers)
    if args.output:
        args.output.mkdir(exist_ok=False,parents=True)
        run(args.output)
    else:
        with tempfile.TemporaryDirectory(prefix="studio-asset-observer-") as temp:
            run(Path(temp))
