"""Compare independent wall-clock publications with deterministic fixed-tick playback."""
import argparse
import json
import math
import re
from pathlib import Path
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/entities"))
from behavior_playback import call, require, table
sys.path.insert(0, str(ROOT / "tools"))
from performance import realtime as analyze, timeline


def run(player, program, output, mode, frames, *extra, start=0):
    output.mkdir()
    samples = output / "frames.csv"
    inputs = output / "inputs.jsonl"
    events = output / "events.jsonl"
    log = call(player, "--headless", "--validate", "--program", program, "--preset", mode, "--time", start,
               "--size", "320x180", "--shadow", 256, "--workers", 2, "--frames", frames, "--no-capture",
               "--interpolate-physics", "--metrics", samples, "--input-log", inputs, "--events", events,
               "--profile", *extra)
    clock = "realtime display_clock=wall" if mode=="live" else "fixed display_clock=samples"
    require("simulation_clock="+clock in log and f"rendered={frames} presented={frames}" in log and
            "Vulkan errors=0 warnings=0" in log and "dropped_events=0" in log, log)
    # Test the launcher decision as well as the direct Session gate cases.
    queues = re.findall(r"^gpu_producer family=(\d+) available=(\d+) separate=(\d+)", log, re.M)
    selected = re.findall(r"^producer_queue=(\w+)", log, re.M)
    prepared = re.findall(r"^warmup_physics_steps=(\d+) ", log, re.M)
    if mode=="live":
        require(len(prepared)==1 and int(prepared[0])>0, "Missing device preparation before realtime start")
        require(len(queues)==1, "Realtime startup omitted producer queue selection")
        family, available, separate = map(int, queues[0])
        require(f"graphics_family={family} " in log and available>=1 and separate==int(available>=2)
                and selected==["same_family" if separate else "shared"], "Incorrect realtime queue route")
    else:
        require(not queues and not selected and not prepared, "Fixed mode inherited realtime preparation")
    rows = table(samples)
    require(len(rows)==frames and all(None not in r and None not in r.values() for r in rows),
            "Missing or incomplete retired frames")
    trace = [json.loads(line) for line in inputs.read_text(encoding="utf8").splitlines()]
    selected = [r for r in trace if r["kind"]=="input"]
    fixed = [r for r in trace if r["kind"]=="fixed_input"]
    require(len(selected)==frames and all(r["frame"]==i and r["tick"]==int(rows[i]["tick"])
                                          for i,r in enumerate(selected)), "Input log or presentation mismatch")
    require(all(r["tick"]==i+1 and r["epoch"]==1 for i,r in enumerate(fixed)), "Lost or replayed fixed input")
    # Producer identity differs, the payload and its logical tick must match
    # the deterministic player byte-for-byte. Validate provenance separately.
    observed = [r for r in trace if r["kind"]=="observed_input"]
    require(bool(observed)==(mode=="live"), "Incorrect live observation source")
    if observed:
        ticks = [r["poll"]["tick"] for r in observed]
        require(ticks[0]==0 and ticks.count(0)==1 and ticks==sorted(ticks) and ticks[-1]<=len(fixed)+1
                and all(r["rate"]==120 and r["epoch"]==1 for r in observed),
                "Missing bootstrap, wrong clock or out-of-order writer observation")
    for item in fixed:
        require(item.pop("independent", None) is (True if mode=="live" else None),
                "Fixed input has the wrong producer identity")
    for row,s in zip(rows,selected):
        row["transport"] = s["transport"]
    return rows, fixed, [json.loads(line) for line in events.read_text(encoding="utf8").splitlines()]


def verify_live(rows):
    last = skipped = 0
    prior = None
    identity = None
    for i,r in enumerate(rows):
        tick = int(r["tick"])
        at = float(r["transport"])
        lag = math.floor((at+1e-9)*120)-tick
        delta = tick-last
        skipped += max(0,delta-1)
        require(int(r["frame"])==i and int(r["version"])==((1<<40)|i) and r["presented"]==r["rt_active"]=="1",
                f"Wrong frame or simulation mode at {i}")
        require(delta>=0 and tick==int(r["sim_tick"])==int(r["px_tick"]) and int(r["rt_source_frame"])<=i,
                f"Future or inconsistent publication at {i}")
        require(int(r["rt_result"]) in range(4) and (int(r["rt_result"])==0)==bool(delta) and
                (r["sim_reused"]=="1")==bool(not delta), f"Wrong reuse decision at {i}")
        require(int(r["rt_lag_ticks"])==lag and lag>=0 and int(r["rt_skipped_total"])==skipped,
                f"Wrong simulation age or counted a skip twice at {i}")
        require(delta==int(r["sim_steps"])==int(r["px_solves"])==
                sum(int(r[k]) for k in ("host_steps","device_steps","unpublished_steps")),
                f"Missing completed steps at frame {i}")
        require(int(r["sim_pressure"])==int(r["sim_rejected"])==0, f"Out of lease slots at {i}")
        require(float(r["rt_acquire_ms"])>=0 and int(r["rt_draw_end_ns"])>=int(r["rt_draw_start_ns"])>0,
                f"Invalid recording timestamps at {i}")
        if tick:
            require(0<int(r["rt_step_start_ns"])<=int(r["rt_ready_ns"])<=int(r["rt_draw_end_ns"]),
                    f"Draw preceded ready step at {i}")
        current = tuple(r[k] for k in ("sim_world","sim_generation"))
        identity = identity or current
        require(current==identity, f"World changed during playback at {i}")
        publication = tuple(r[k] for k in ("sim_sequence","sim_tick","sim_slot","rt_step_start_ns","rt_ready_ns"))
        if prior and not delta:
            require(publication==prior and int(r["px_submits"])==0, f"Stale frame changed receipt at {i}")
        prior = publication
        last = tick
    return last,skipped


def mixed_startup(player, node, out):
    """Fixed clocks expose even a one-step leak from the disposable warmup world."""
    program = out/"mixed.ir.json"
    call(node, "authoring/build.mjs", "--out", program, "tests/runtime/startup.ts")

    def capture(name, warm):
        prefix = out/name
        log = call(player, "--headless", "--validate", "--program", program, "--preset", "fixed",
                   "--time", 0, "--fps", 120, "--rate", 120, "--pad", "--fluid",
                   "--no-capture", "--size", "768x432", "--shadow", 256, "--frames", 331,
                   "--metrics", prefix.with_suffix(".csv"), "--shot", prefix.with_suffix(".png"),
                   "--events", prefix.with_suffix(".jsonl"), "--input-log", prefix.with_suffix(".inputs"),
                   "--interpolate-physics", "--profile", *(["--prewarm"] if warm else []))
        require(("warmup_physics_steps=" in log)==warm and "physics steps=330 " in log and
                "Vulkan errors=0 warnings=0" in log and "dropped_events=0" in log,log)
        frames = table(prefix.with_suffix(".csv"))
        require(len(frames)==331 and all(int(r["tick"])==i and r["presented"]=="1" and
                None not in r and None not in r.values() for i,r in enumerate(frames)), "Lost physics frame")
        fields = [k for k in frames[0] if not k.endswith(("_ms","_ns")) and k not in {"gpu_start_ticks","gpu_end_ticks"}]
        outputs = [(out/(name+suffix)).read_bytes() for suffix in (".inputs",".jsonl",".png","-right.png")]
        require(all(outputs) and outputs[-1]!=outputs[-2], "Missing events or independent stereo")
        return fields,frames,outputs

    fields,a,cold = capture("cold",False)
    other,b,prepared = capture("prepared",True)
    require(fields==other and prepared==cold,"Startup changed input, events or a stereo layer")
    for i,(left,right) in enumerate(zip(a,b,strict=True)):
        diff = [k for k in fields if left[k]!=right[k]]
        require(not diff,f"Mixed preparation changed frame {i}: {diff}")
    print(f"Verified {len(a)} fixed frames, {len(fields)} fields, inputs, events and both eyes after contact")


def check(player, node, out):
    scene = out / "program.ir.json"
    call(node, "authoring/build.mjs", "--out", scene, "tests/runtime/startup.ts")
    live, inputs, events = run(player,scene,out/"live","live",105)
    last, skipped = verify_live(live)
    require(last>1 and last<=len(inputs), "Worker made no progress or omitted input")
    steps = analyze.read_steps(out/"live"/"frames.csv.steps.csv")
    joined = timeline.report(out/"live"/"frames.csv")
    result = joined["epochs"][0]["cpu"]
    gpu = joined["device"]
    require(gpu["counts"]["submitted"]==sum(int(s["submits"]) for s in steps)
            and gpu["counts"]["interrupted"]<=1, "Incomplete device trace")
    if gpu["available"]:
        require(gpu["graphicsIntervals"]==len(live) and gpu["measured"]["left_ms"]>0 and
                gpu["counts"]["sceneBatches"]==gpu["counts"]["publicationIntervals"]>0 and
                gpu["counts"]["otherSubmissions"]==0 and gpu["direct"]["right_ms"]>0 and
                gpu["coverage"]["coveredMs"]>0 and gpu["chain"]["firstUses"]>0,
                "Incomplete producer coverage or extra release submission")
    (out/"joined.json").write_text(json.dumps(joined,indent=2,allow_nan=False)+"\n",encoding="utf8")
    writer = result["writer"]
    schedule = writer["schedule"]
    c = schedule["counts"]
    require(c["steps"] > 0 and c["submits"] > 0 and c["inputs"] >= c["displayedInputs"] > 0 and
            schedule["ms"]["solver"]["n"]==c["steps"], "Missing writer schedule or queue costs")
    require(last<=writer["published"]<=len(inputs) and writer["attempts"]>=len(inputs) and
            writer["cancelled"]<=1, "Incomplete or duplicated fixed-step timings")
    (out/"overlap.json").write_text(json.dumps(result,indent=2,allow_nan=False)+"\n",encoding="utf8")
    # Stop may drain a completed but undisplayed tick. Compare every consumed
    # input and all *displayed* receipts, never line up two wall-clock frames.
    reference, expected, edges = run(player,scene,out/"fixed","fixed",len(inputs)+1,"--fps",120,"--rate",120)
    require(all(r["rt_active"]=="0" and int(r["tick"])==i for i,r in enumerate(reference)),
            "Wrong reference clock")
    require(not (out/"fixed"/"frames.csv.steps.csv").exists(), "Fixed-clock run leaked a realtime trace")
    require(inputs==expected, "Worker consumed different fixed input")
    fields = ("tick","grabbed","body_id","hand_table","valid","contacts_sampled",
              "hand_x","hand_y","hand_z","prop_x","prop_y","prop_z")
    for i,r in enumerate(live):
        correct = reference[int(r["tick"])]
        diff = {k:(r[k],correct[k]) for k in fields if r[k]!=correct[k]}
        require(not diff, f"Physics diverged at live frame {i} and tick {r['tick']}: {diff}")
    def logical(records):
        return [{k:v for k,v in r.items() if k not in ("frame","sampleTick")} for r in records if r["tick"]<=last]
    require(logical(events)==logical(edges), "Lost or duplicated a logical event")
    # Start a new player from a nonzero transport without changing content.
    # The boot receipt stays available while the writer reconstructs the prefix.
    sought, seek_inputs, _ = run(player,scene,out/"seek","live",42,start=.125)
    final,_ = verify_live(sought)
    require(int(sought[0]["tick"])==0 and int(sought[0]["rt_lag_ticks"])==15 and final>=15,
            "Seek exposed unready state or never caught up")
    require(final<len(reference) and seek_inputs[:final]==expected[:final],
            "Seek reconstructed a different input prefix")
    for r in sought:
        correct = reference[int(r["tick"])]
        require(all(r[k]==correct[k] for k in fields), "Seek returned the wrong physical state")
    timeline.report(out/"seek"/"frames.csv")
    paused, trace, _ = run(player,scene,out/"paused","live",12,"--paused")
    require(not timeline.report(out/"paused"/"frames.csv")["device"]["available"], "Invented solver timestamps")
    require(verify_live(paused)==(0,0) and not trace and
            not analyze.read_steps(out/"paused"/"frames.csv.steps.csv"), "Paused clock consumed a fixed tick")
    print(f"Verified {len(live)} live frames, {len(inputs)} fixed inputs, {last} displayed ticks, "
          f"{skipped} skipped receipts, {len(events)} events and seek to tick 15 against 120 Hz playback")


if __name__ == "__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("--player", required=True, type=Path)
    cli.add_argument("--node", default="node")
    cli.add_argument("--mixed-startup",action="store_true")
    args = cli.parse_args()
    with tempfile.TemporaryDirectory(prefix="studio-realtime-") as temp:
        test = mixed_startup if args.mixed_startup else check
        test(args.player.resolve(),args.node,Path(temp))
