"""Measure real desktop preview and stereo recording. Creates its own run and never overwrites one."""
from __future__ import annotations
import argparse
import csv
import ctypes as ct
from ctypes import wintypes as win
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import statistics
import subprocess
import sys
import time


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def stats(values):
    series=sorted(values)
    if not series: return None
    def p(x): return series[math.ceil(x*len(series))-1]
    return dict(n=len(series),mean=sum(series)/len(series),p50=p(.5),p95=p(.95),p99=p(.99),maximum=series[-1])


class ProcessMemory(ct.Structure):
    _fields_=[("Size",win.DWORD),("Faults",win.DWORD)]+[(key,ct.c_size_t) for key in (
        "PeakWorkingSet","WorkingSet","PeakPaged","Paged","PeakNonpaged","Nonpaged",
        "Commit","PeakCommit","Private")]


def measure(cmd,out):
    require(os.name=="nt","This desktop memory probe needs Windows")
    api=ct.WinDLL("kernel32",use_last_error=True)
    op=api.OpenProcess
    op.argtypes=[win.DWORD,win.BOOL,win.DWORD]
    op.restype=win.HANDLE
    get=api.K32GetProcessMemoryInfo
    get.argtypes=[win.HANDLE,ct.POINTER(ProcessMemory),win.DWORD]
    get.restype=win.BOOL
    close=api.CloseHandle
    close.argtypes=[win.HANDLE]
    close.restype=win.BOOL
    memory=ProcessMemory()
    memory.Size=ct.sizeof(memory)
    begin=time.monotonic()
    display_start=None
    log=out/"studio.log"
    with log.open("xb") as stream, (out/"memory.csv").open("x",newline="",encoding="utf-8") as samples:
        writer=csv.writer(samples)
        writer.writerow(["elapsed_s","preview_elapsed_s","resident","peak_resident","private","peak_commit","faults"])
        # This is a real SDL/Vulkan desktop swapchain. Only the console subprocess is hidden.
        proc=subprocess.Popen(cmd,cwd=out,stdout=stream,stderr=subprocess.STDOUT,creationflags=subprocess.CREATE_NO_WINDOW)
        handle=op(0x0410,False,proc.pid)  # query information and read memory counters
        try:
            if not handle: raise ct.WinError(ct.get_last_error())
            while proc.poll() is None:
                elapsed=time.monotonic()-begin
                require(elapsed<120,"live capture timed out")
                if display_start is None and log.stat().st_size:
                    with log.open("rb") as device_log:
                        if b"start extent=" in device_log.read(65536):
                            display_start=elapsed
                if get(handle,ct.byref(memory),memory.Size):
                    writer.writerow([elapsed,"" if display_start is None else elapsed-display_start,
                                     memory.WorkingSet,memory.PeakWorkingSet,memory.Private,
                                     memory.PeakCommit,memory.Faults])
                elif proc.poll() is None: raise ct.WinError(ct.get_last_error())
                try: proc.wait(timeout=.02)
                except subprocess.TimeoutExpired: pass
        finally:
            if handle: close(handle)
            if proc.poll() is None: proc.kill()
            proc.wait()
    require(not proc.returncode,f"engine exit {proc.returncode}, see {log}")
    return (time.monotonic()-begin)*1000


def decode_camera(out,rows,log,width,height,rate,photo_warmup):
    take,=(out/"photos").glob("take-*")
    manifest=[json.loads(line) for line in (take/"manifest.jsonl").read_text(encoding="utf-8").splitlines()]
    submitted=[row for row in rows if int(row["photo"])]
    frame_bytes=width*height*24
    photo=re.search(r"photos submitted=(\d+) written=(\d+) dropped=(\d+) failed=0 invalid=0 nonfinite=0 peak_bytes=(\d+)",log)
    require(photo,"camera did not produce a clean summary")
    total,written,dropped,peak=map(int,photo.groups())
    require(total==len(submitted)==written+dropped and written>0,"camera counters disagree")
    require(int(submitted[0]["frame"])==photo_warmup,"wrong camera start frame")
    cap=min(3*width*height*24,256*1024**2)
    require(peak<=cap,"camera exceeded its snapshot payload limit")
    index=0
    images=[]
    for entry in manifest:
        n=entry.get("count",1)
        require(entry["index"]==index and n>=1 and index+n<=total,"missing or duplicate capture index")
        row=submitted[index]
        stamp=entry["timing"]
        require((entry["frame"],entry["version"],stamp["physicsTick"])==
                (int(row["frame"]),int(row["version"]),int(row["tick"])),"wrong frame/scene/tick")
        for actual,expected in (("inputSeconds","input_s"),("animationSeconds","animation_s"),
                                ("sampleSeconds","sample_s"),("displaySeconds","display_s"),
                                ("simulationSeconds","sim_s")):
            require(abs(stamp[actual]-float(row[expected]))<1.e-6,f"wrong {actual}")
        require((entry["width"],entry["height"],entry["layers"])==(width,height,2),"wrong stereo dimensions")
        if entry["status"]=="written":
            require(int(row["render_readback_bytes"])>=frame_bytes,"written exposure did not read stereo RGBA16F + Z")
            require(entry["depthMeters"] and entry["eyes"]==["left","right"],"missing eye or depth channel")
            folder=take/entry["path"]
            require(folder.resolve().parent==take.resolve(),"unexpected bundle path")
            require(json.loads((folder/"frame.json").read_text(encoding="utf-8"))==entry,"inconsistent sidecar")
            require(sum((folder/name).stat().st_size for name in entry["files"])==entry["imageBytes"],
                    "wrong image byte count")
            images.append(entry)
        elif entry["status"]=="gaps":
            require(entry["dropped"]==n and entry["lastFrame"]==int(submitted[index+n-1]["frame"]),
                    "coalesced gaps do not match")
        else:
            require(entry["status"]=="dropped" and entry.get("reason"),"unexplained image loss")
        index+=n
    require(index==total and len(images)==written,"camera journal has missing entries")
    require(not list(take.glob("*.pending")),"unpublished scratch bundles")
    # Realtime sampling may bypass nominal exposure times entirely when a display frame is late.
    origin=float(submitted[0]["sample_s"])
    nominal=math.floor((float(rows[-1]["time_s"])-origin+1.e-8)*rate)+1
    require(nominal>=total,"multiple submissions in a single exposure interval")
    skipped=re.search(r"photos submitted=.* skipped=(\d+)",log)
    if skipped: require(int(skipped[1])==nominal-total,"skipped exposure count disagrees with clock")
    slots=[math.floor((float(row["sample_s"])-origin+1.e-8)*rate) for row in submitted]
    require(slots==sorted(set(slots)) and slots[-1]==nominal-1,"invalid exposure grid")
    jitter=[1000*(float(row["sample_s"])-origin-slot/rate) for row,slot in zip(submitted,slots)]
    bytes_saved=sum(entry["imageBytes"] for entry in images)
    write_ms=sum(entry["writeMs"] for entry in images)
    capture=dict(submitted=total,written=written,dropped=dropped,nominal=nominal,skippedBeforeSubmit=nominal-total,
                 photoWarmup=photo_warmup,photoHz=rate,exposureLagMs=stats(jitter),
                 peakPendingBytes=peak,snapshotLimitBytes=cap,imageBytes=bytes_saved,
                 imageMiBPerWriterSecond=bytes_saved*1000/(1024**2*write_ms),
                 imageMiBPerNominalSecond=bytes_saved*rate/(1024**2*nominal),
                 writerMs=stats([entry["writeMs"] for entry in images]),
                 latencyMs=stats([entry["latencyMs"] for entry in images]))
    cached=re.search(r"photos submitted=.* snapshot_peak_bytes=(\d+) reused=(\d+)",log)
    if cached:
        envelope,reused=map(int,cached.groups())
        require(peak<=envelope<=cap and 0<=reused<=written,"invalid snapshot pool counters")
        capture.update(peakSnapshotBytes=envelope,reusedSnapshots=reused)
    handoffs=re.search(r"handoffs=(\d+) handoff_bytes=(\d+) skipped_readbacks=(\d+)",log)
    if handoffs:
        count,shared,avoided=map(int,handoffs.groups())
        require(count<=written and shared==count*frame_bytes,"invalid mapped readback accounting")
        require(avoided<=dropped,"more skipped GPU copies than drops")
        # A simultaneous desktop grab can add a separate readback on a drop.
        require(sum(int(row["render_readback_bytes"])<frame_bytes for row in submitted)<=avoided,
                "unreported readback skip")
        capture.update(readbackHandoffs=count,handoffBytes=shared,skippedReadbacks=avoided,
                       savedReadbackBytes=avoided*frame_bytes)
    if "copyMs" in images[0]:
        for entry in images:
            require(0<=entry["copyMs"]<=entry["admissionMs"] and entry["queueMs"]>=0 and
                    abs(entry["admissionMs"]+entry["queueMs"]+entry["writeMs"]-entry["latencyMs"])<1.e-6,
                    "capture costs disagree")
        for field in ("copyMs","admissionMs","queueMs"):
            capture[field]=stats([entry[field] for entry in images])
    return capture


def inspect(out,frames,warmup,width,height,rate,wall,photo_warmup=0):
    log=(out/"studio.log").read_text(encoding="utf-8",errors="replace")
    require("Vulkan errors=0 warnings=0" in log and "dropped_events=0" in log,"runtime errors or dropped events")
    timing=re.search(r"rendered=(\d+) presented=(\d+) wall_ms=([\d.]+)",log)
    require(timing and int(timing[1])==int(timing[2])==frames,"preview stopped early")
    with (out/"metrics.csv").open(encoding="utf-8-sig",newline="") as stream:
        rows=list(csv.DictReader(stream))
    require(len(rows)==frames and all(int(r["frame"])==i and int(r["presented"]) and int(r["valid"])
            for i,r in enumerate(rows)),"invalid or missing display frame")
    with (out/"memory.csv").open(encoding="utf-8-sig",newline="") as stream:
        memory=list(csv.DictReader(stream))
    result=dict(frames=frames,warmup=warmup,processMs=wall,renderWallMs=float(timing[3]),
                peakCommit=max(int(r["peak_commit"]) for r in memory),
                peakResident=max(int(r["peak_resident"]) for r in memory),
                peakPrivateSample=max(int(r["private"]) for r in memory),
                readbackBytes=sum(int(r["render_readback_bytes"]) for r in rows))
    vma={point:int(value) for point,value in re.findall(r"vma point=(\w+) allocations=\d+ allocation_bytes=(\d+)",log)}
    require(set(vma)>={"loaded","retired"},"missing allocation counters")
    result["vmaAllocationBytes"]=vma
    # The flushed startup message can be observed up to one memory poll late.
    # Leave a margin at either end so teardown and final writer drain stay out.
    begin=float(rows[max(warmup,photo_warmup)]["display_s"])+.05
    end=float(rows[-1]["display_s"])-.05
    active=[int(r["private"]) for r in memory
            if r.get("preview_elapsed_s") and begin<=float(r["preview_elapsed_s"])<=end]
    if len(active)>=20:
        n=len(active)//4
        result["previewPrivateBytes"]=dict(samples=len(active),minimum=min(active),maximum=max(active),
                                          firstQuarterMedian=statistics.median(active[:n]),
                                          lastQuarterMedian=statistics.median(active[-n:]))
    if rate: result["capture"]=decode_camera(out,rows,log,width,height,rate,photo_warmup)
    else: require(not any(int(r["photo"]) for r in rows),"camera-free control contains a photo request")
    sample=rows[warmup:]
    dt=[1000*(float(b["display_s"])-float(a["display_s"])) for a,b in zip(sample,sample[1:])]
    require(min(dt)>0,"non-monotonic preview clock")
    result["previewIntervalMs"]=stats(dt)
    result["previewIntervalMs"]["over90HzBudget"]=sum(x>1000/90 for x in dt)
    for field in ("frame_ms","gpu_ms","wait_ms","physics_ms","submit_ms","read_ms"):
        result[field]=stats([float(r[field]) for r in sample])
    if rate:
        result["photoGpuCopyMs"]=stats([float(r["read_ms"]) for r in sample if int(r["photo"])])
    return result


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine",required=True,type=Path)
    parser.add_argument("--program",type=Path,default=Path("creation/relay.ir.json"))
    parser.add_argument("--out",required=True,type=Path)
    parser.add_argument("--size",default="800x450")
    parser.add_argument("--window",default="960x540")
    parser.add_argument("--samples",type=int,choices=(1,2,4,8),default=4)
    parser.add_argument("--frames",type=int,default=240)
    parser.add_argument("--warmup",type=int,default=30)
    parser.add_argument("--photo-hz",type=float,default=24,help="Use 0 for a preview-only control")
    parser.add_argument("--photo-warmup",type=int,default=0,help="Defer the first exposure by N desktop frames")
    mode=parser.add_mutually_exclusive_group()
    mode.add_argument("--require-no-gaps",action="store_true")
    mode.add_argument("--expect-drops",action="store_true")
    parser.add_argument("--disk-mib-s",type=int,default=0,help="Artificially pace the writer")
    parser.add_argument("--desktop-shot",action="store_true")
    parser.add_argument("--vsync",action="store_true")
    parser.add_argument("--validate",action="store_true")
    args=parser.parse_args()
    width,height=map(int,args.size.lower().split("x"))
    require(1<=width<=3840 and 1<=height<=2160 and 0<=args.warmup<=args.frames-3,"bad dimensions or warmup")
    require(0<=args.photo_hz<=240 and 0<=args.disk_mib_s<=4096,"invalid camera settings")
    require(0<=args.photo_warmup<args.frames,"invalid camera warmup")
    require(args.photo_hz or not (args.photo_warmup or args.require_no_gaps or args.expect_drops or args.disk_mib_s),
            "preview-only run does not accept recording parameters")
    engine=args.engine.resolve(strict=True)
    program=args.program.resolve(strict=True)
    out=args.out.resolve()
    out.mkdir(exist_ok=False,parents=True)
    # One stereo submission per frame at most. Allow 40 B/pixel for both eyes
    # including Z, mosaics and uncompressed RGB previews, plus headers per frame.
    estimate=(width*height*40+1024**2)*args.frames if args.photo_hz else 0
    if shutil.disk_usage(out).free<estimate:
        print("Warning: recording on every display frame could exceed free space. "
              "Plan for the requested pair rate and measured run length.",file=sys.stderr)
    cmd=[str(engine),"--program",str(program),"--view","pair","--window",args.window,"--size",args.size,
         "--frames",str(args.frames),"--samples",str(args.samples),"--no-loop","--profile","--metrics",
         str(out/"metrics.csv")]
    if not args.vsync: cmd.append("--no-vsync")
    if args.validate: cmd.append("--validate")
    if args.desktop_shot: cmd+=["--desktop-shot",str(out/"desktop.png")]
    if args.photo_hz:
        cmd+=["--capture",str(out/"photos"),"--depth","--photo-hz",str(args.photo_hz)]
        if args.photo_warmup: cmd+=["--photo-warmup",str(args.photo_warmup)]
        if args.disk_mib_s: cmd+=["--disk-mib-s",str(args.disk_mib_s)]
    inputs=dict(command=cmd,engineSha256=hashlib.sha256(engine.read_bytes()).hexdigest(),
                programSha256=hashlib.sha256(program.read_bytes()).hexdigest())
    (out/"inputs.json").write_text(json.dumps(inputs,indent=2),encoding="utf-8")
    elapsed=measure(cmd,out)
    report=inspect(out,args.frames,args.warmup,width,height,args.photo_hz,elapsed,args.photo_warmup)
    result=json.dumps(report,indent=2)
    (out/"summary.json").write_text(result+"\n",encoding="utf-8")
    print(result)
    if args.require_no_gaps:
        require(report["capture"]["nominal"]==report["capture"]["written"],"lost realtime exposures")
    if args.expect_drops:
        require(report["capture"]["dropped"]>0,"slow disk did not exercise backpressure")


if __name__=="__main__":
    main()
