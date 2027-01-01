"""Keep terminal actions, ownership, fixed inputs and both eyes on the retiring epoch."""
import argparse
import json
from pathlib import Path
import tempfile
import subprocess
import sys

from control_ipc import call, require
from frame_compare import compare_frames
from behavior_playback import table, write
sys.path.insert(0,str(Path(__file__).resolve().parents[2]/"tools"))
from performance import timeline


def lines(p):
    return [json.loads(v) for v in p.read_text(encoding="utf8").splitlines()]


def surface(player, source, end, out, runtime=None):
    out.mkdir()
    xr=runtime is not None
    count=26 if xr else 64
    env=None
    flags=["--window","800x450","--size","320x180"]
    if xr:
        sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"xr"))
        from mock_run import test_environment
        env=test_environment(runtime,out)
        env.update(STUDIO_TEST_XR_ASYNC="1",STUDIO_TEST_XR_RELEASED=str(out/"released.rgba"))
        flags=["--headless","--xr"]
    metrics=out/"frames.csv"
    cmd=[player,*flags,"--program",source,"--preset","live","--time",str(end-.05),"--frames",str(count),
         "--rate","120","--loop","--shadow","256","--workers","2","--validate","--profile",
         "--capture",out/"take","--events",out/"events.jsonl","--input-log",out/"input.jsonl","--metrics",metrics]
    result=subprocess.run(cmd,cwd=out,env=env,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,
                          encoding="utf-8",errors="replace",timeout=70)
    log=result.stdout
    (out/"run.log").write_text(log,encoding="utf-8")
    require(result.returncode==0 and "Vulkan errors=0 warnings=0" in log and
            "terminal_captures=1" in log and "dropped_events=0" in log,log[-1600:])
    frames=table(metrics)
    joined=timeline.report(metrics)
    require(joined["displays"]==joined["samples"]==count and joined["output"]["status"]=={"written":2}
            and [d["epoch"] for d in joined["epochs"]]==[1,2], "Missing acquired display or extra sample")
    action,=[e for e in lines(out/"events.jsonl") if e.get("name")=="clear"]
    i=action["frame"]
    sample=frames[i]
    require(action["presented"] and action["sampleTick"]==int(sample["tick"]) and action["epoch"]==1 and
            action["commands"]==4 and sample["camera_action"]=="1" and float(sample["sample_s"])==end and
            int(sample["version"])>>40==1 and int(frames[i+1]["version"])>>40==2, "Reattributed terminal event")
    terminal,final=[json.loads(p.read_bytes()) for p in sorted((out/"take").glob("*/f*/frame.json"))]
    timing=terminal["timing"]
    require(terminal["version"]==int(sample["version"]) and terminal["frame"]==i and
            timing["physicsTick"]==int(sample["tick"]) and timing["sampleSeconds"]==end and
            abs(timing["displaySeconds"]-float(sample["display_s"]))<1e-6 and
            final["version"]==int(frames[-1]["version"]) and terminal["layers"]==2,
            "Mismatched terminal receipt or stale display clock")
    if xr:
        polls=[r for r in lines(out/"device.jsonl") if r["type"]=="frame"]
        times=[p["predictedDisplayNs"] for p in polls if p["frame"] not in (9,10)]
        inputs=[r for r in lines(out/"input.jsonl") if r["kind"]=="input"]
        require(len(polls)==28 and times==[int(r["xr_predicted_ns"]) for r in frames]==
                [int(r["xr"]["predictedNs"]) for r in inputs] and timing["predictedDisplayNs"]==times[i],
                "A terminal image consumed a stale or missing prediction")
        require((out/"released.rgba").stat().st_size==2*count*160*96*4,"Lost XR image")
        elapsed=(times[i+1]-times[0])*1e-9
    else:
        require("predictedDisplayNs" not in timing, "Unexpected prediction on desktop")
        starts=[int(r["frame_start_ns"]) for r in frames[:i+2]]
        elapsed=sum(min(.1,(b-a)*1e-9) for a,b in zip(starts,starts[1:]))
    require(abs(float(frames[i+1]["time_s"])-(elapsed-.05))<1e-6,"Lost elapsed time after surface cut")
    print(out.name,"frames",count,"terminal",i,"sample",sample["tick"],"next",frames[i+1]["time_s"])


def check(player, node, root, hidden, runtime):
    root.mkdir(parents=True, exist_ok=True)
    program = root/"end.ir.json"
    call(node, "authoring/build.mjs", "--out", program, "tests/entities/behaviors.ts")
    ir = json.loads(program.read_bytes())
    end = ir["duration"]
    last = round(end*120)
    seq = ir["sequence"]
    seq["markers"] = [{"at":0,"name":"origin"}, {"at":end-.018,"name":"set"},
                      {"at":end,"name":"clear","capture":True}]
    seq["ownership"] = [{"at":end-.037,"until":end-.003,"owner":"replay"}]
    seq["replay"] = [{"at":0,"position":[0,1,0],"grip":False}]
    ir["behaviors"]["rules"][0]["actions"].append({"op":"capture"})
    write(program, ir)

    def play(name, *options, start=end-.05, fps=20, capture=True, workers=0, source=program):
        folder = root/name
        folder.mkdir()
        paths = ["--capture", folder/"take"] if capture else ["--no-capture"]
        log = call(player, "--program", source, "--headless", "--validate", "--profile",
                   "--size", "256x144", "--shadow", 256, "--time", start, "--frames", 3,
                   "--fps", fps, "--rate", 120, "--workers", workers, "--metrics", folder/"frames.csv",
                   "--events", folder/"events.jsonl", "--input-log", folder/"input.jsonl", *paths, *options)
        (folder/"player.log").write_text(log, encoding="utf8")
        require("Vulkan errors=0 warnings=0" in log and "dropped_events=0" in log and "presented=3 " in log,log)
        frames = table(folder/"frames.csv")
        events = lines(folder/"events.jsonl")
        trace = lines(folder/"input.jsonl")
        photos = sorted((folder/"take").glob("*/f*/frame.json"))
        print(name, [(r["time_s"],r["tick"],r["presented"],r["photo"]) for r in frames],
              [(e["epoch"],e.get("name",e["owner"])) for e in events if e["type"] in ("marker","ownership")],
              flush=True)
        return frames, events, [r for r in trace if r["kind"]=="fixed_input"], photos

    def tail(events):
        return [e for e in events if e["epoch"]==1 and e["transport"]>end-.05]

    def logical(events):
        return [{k:v for k,v in e.items() if k not in ("frame","sampleTick","presented")} for e in events]

    ref_frames, ref, solved, raw = play("linear")
    expected = tail(ref)
    require([(e.get("name",e["owner"]),e["commands"]) for e in expected]
            ==[("replay",0),("set",5),("timeline",0),("clear",4)], expected)
    require(len(raw)==2 and ref_frames[1]["photo"]=="1", "Invalid linear control")
    for name, options, capture, fps, workers in [
        ("dry",[],False,20,0), ("serial",[],True,20,0),
        ("prefetch",["--prepare-loop","--pipeline-simulation","--parallel-frame"],True,19,3)
    ]:
        frames, events, fixed, photos = play(name,"--loop",*options,capture=capture,fps=fps,workers=workers)
        old = tail(events)
        require(logical(old)==logical(expected), f"{name} lost retiring actions {old}, expected {expected}")
        require(all(e["presented"] is False for e in old), "Retiring actions attributed to the next display")
        require([e["serial"] for e in events if e["epoch"]==1]==list(range(1,len(ref)+1)), "Event replay or loss")
        require([e["name"] for e in events if e["epoch"]==2 and e["type"]=="marker"]==["origin"],
                "New epoch did not restart exactly once")
        require([e for e in fixed if e["epoch"]==1]==solved[:last], "Incorrect retired solver prefix")
        shown = [r for r in frames if r["presented"]=="1"]
        require([int(r["presentation"]) for r in shown]==[0,1,2] and
                [int(r["version"])>>40 for r in shown]==[1,2,2] and
                abs(float(shown[1]["time_s"])-(1/fps-.05))<1e-6 and shown[1]["sim_steps"]==shown[1]["tick"],
                "Retirement stole a display or mixed simulation epochs")
        if not capture:
            require(len(frames)==3 and not photos and all("frame" not in e and "sampleTick" not in e for e in old),
                    "Disabled capture rendered or acknowledged a nonexistent frame")
            continue
        require(len(frames)==4 and len(photos)==2 and frames[1]["photo"]=="1", "Missing or duplicate capture")
        require(all(e["frame"]==1 and (not e["commands"] or e["sampleTick"]==last) for e in old),
                "Wrong capture receipt")
        metadata, final = [json.loads(p.read_bytes()) for p in photos]
        require(metadata["frame"]==1 and metadata["version"]==int(frames[1]["version"]) and
                metadata["version"]>>40==1 and metadata["timeSeconds"]==end and metadata["layers"]==2 and
                "displaySeconds" not in metadata["timing"] and metadata["timing"]["physicsTick"]==last and
                final["version"]>>40==2 and final["frame"]==3, "Mixed capture and display identities")
        # PNG metadata intentionally differs by the display timestamp.
        diff = compare_frames(raw[0].parent, photos[0].parent)
        require(diff["images"]==2 and not diff["channels"], diff)

    # Entering a new epoch at startup has no previously admitted interval.
    frames, events, fixed, photos = play("initial","--loop", start=end)
    require(len(frames)==3 and len(photos)==1 and not tail(events) and
            all(r["epoch"]==2 for r in fixed), "Synthesized a cycle before startup")


    # An old writer can be hundreds of steps behind on seek. Close the
    # authored timeline on its last published sample, without forcing tick 960.
    live = root/"live.ir.json"
    call(node, "authoring/build.mjs", "--out", live, "tests/runtime/startup.ts")
    startup = json.loads(live.read_bytes())
    write(live, {**ir, "contract":{**ir["contract"], "startup":startup["contract"]["startup"]},
                 "runtime":startup["runtime"]})
    frames, events, fixed, photos = play("live","--loop","--preset","live", source=live, fps=15, workers=2)
    old = tail(events)
    require([(e.get("name",e["owner"]),e["commands"]) for e in old]
            ==[("replay",0),("set",5),("timeline",0),("clear",4)], old)
    require(len(frames)==4 and len(photos)==2 and frames[1]["presented"]=="0"
            and int(frames[1]["version"])>>40==1 and int(frames[2]["version"])>>40==2, "Live epoch mismatch")
    joined = timeline.report(root/"live"/"frames.csv")
    require([e["epoch"] for e in joined["epochs"]]==[1,2] and joined["displays"]==3 and
            joined["output"]["status"]=={"written":2}, "Lost cross-epoch delivery receipts")
    receipt = json.loads(photos[0].read_bytes())
    tick = int(frames[1]["tick"])
    require(tick<=last and receipt["timing"]["physicsTick"]==tick
            and receipt["version"]==int(frames[1]["version"])
            and [s["tick"] for s in fixed if s["epoch"]==1]==list(range(1,tick+1)),
            "Live closure captured an unpublished step")
    for e in old:
        if e["commands"]:
            require(e["sampleTick"]==tick and e.get("firstInputTick",0)<=tick, "Invented live input receipt")

    if hidden:
        surface(hidden.resolve(),live,end,root/"desktop")
    if runtime:
        surface(player,live,end,root/"xr",runtime)

    # A marker in the fractional remainder has no subsequent fixed input.
    ir["duration"] = end+.004
    seq["markers"][-1].update(at=end+.004, capture=False)
    ir["behaviors"]["rules"][0]["actions"].pop()
    fractional = write(root/"fractional.ir.json", ir)
    frames, events, _, photos = play("fractional","--loop", source=fractional, fps=17)
    require(len(frames)==3 and len(photos)==1 and [e.get("name") for e in tail(events)]==[None,"set",None,"clear"]
            and "firstInputTick" not in tail(events)[-1], "Spurious draw or input beyond the lifetime boundary")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--player", type=Path, required=True)
    parser.add_argument("--node", default="node")
    parser.add_argument("--out", type=Path)
    parser.add_argument("--hidden", type=Path)
    parser.add_argument("--runtime", type=Path)
    args = parser.parse_args()
    if args.out:
        check(args.player.resolve(), args.node, args.out.resolve(), args.hidden, args.runtime)
    else:
        with tempfile.TemporaryDirectory(prefix="studio-boundaries-") as temp:
            check(args.player.resolve(), args.node, Path(temp), args.hidden, args.runtime)
