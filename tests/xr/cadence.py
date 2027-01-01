"""Exercise changing display predictions and loss of input on the live player."""
from __future__ import annotations

import argparse
import csv
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from check_async import realtime, records, require
from mock_run import test_environment

sys.path.insert(0, str(Path(__file__).resolve().parents[2]/"tools/observe"))
import xr_timing


def play(player, runtime, out, sustained):
    out.mkdir(parents=True)
    env=test_environment(runtime,out)
    env.update(STUDIO_TEST_XR_ASYNC="1", STUDIO_TEST_XR_VARIABLE="1",
               STUDIO_TEST_XR_RELEASED=str(out/"released.rgba"))
    if sustained:
        env["STUDIO_TEST_XR_SUSPEND"]="1"
    cmd=[player, "--headless", "--xr", "--program", player.parent/"authoring/studio.ir.json",
         "--frames", "64", "--rate", "120", "--validate", "--profile", "--no-capture",
         "--interpolate-physics", "--workers", "2", "--metrics", out/"frames.csv",
         "--input-log", out/"input.jsonl", "--views", out/"views.csv"]
    step=subprocess.run(cmd, cwd=out, env=env, capture_output=True, timeout=130,
                        text=True, encoding="utf8", errors="replace")
    text=step.stdout+"\n"+step.stderr
    (out/"run.log").write_text(text, encoding="utf8")
    require(step.returncode==0, text[-1600:])


def check_delivery(device, inputs, frames, views, images, extra):
    polls=[p for p in inputs if p["kind"]=="controller"]
    selected=[p for p in inputs if p["kind"]=="input"]
    fixed=[p for p in inputs if p["kind"]=="fixed_input"]
    require(len(polls)==len(device)==96+extra and len(selected)==len(frames)==len(views)==64,
            "Lost a poll or a frame")
    timing=xr_timing.inspect(inputs)
    require(timing.get("display")=={"periodNs":[8333333,11111111,13888889],"changes":3}
            and timing["counts"]["syncUnavailable"]==19, "Focus or display cadence mismatch")
    # Independent of the native mock's state machine. A missed prediction is
    # different from a refresh change. The transport clamps long pauses to 100ms.
    predicted=3000000000
    last=None
    transport=ordinal=0
    for f,(mock,poll) in enumerate(zip(device,polls),1):
        period=8333333 if 13<=f<=32 else 13888889 if 33<=f<=76+extra else 11111111
        predicted+=period*(3 if f in (18,85+extra) else 1)
        show=f not in (9,10) and not 37<=f<=66+extra
        focus=not 25<=f<=72+extra
        active=focus and f!=11
        mask=3 if active else 0
        require(mock["frame"]==f and mock["predictedDisplayNs"]==predicted and mock["periodNs"]==period
                and mock["layers"]==int(show) and mock["restarted"]==(f>80+extra) and mock["focus"]==focus
                and mock["poseMask"]==mock["gripMask"]==mask, f"Device transition {f}")
        require(poll["rendered"]==show, f"Wrong visibility {f}")
        for side in ("left","right"):
            data=poll[side]
            require(data["predictedNs"]==str(predicted) and data["focus"]==active,
                    f"Controller observation {f} {side}")
            if not active:
                require(not any(data[k] for k in ("armed","grip","tracked","gripActive","pressed","hostSync")),
                        f"Unfocused controller {f} {side}")
            if f in (24,80+extra):
                require(data["grip"], f"Missing held grip {f} {side}")
            if f in (25,81+extra):
                require(data["cancelled"] and not data["grip"]
                        and data["revision"]>polls[f-2][side]["revision"], f"Stale grip {f} {side}")
            if 25<f<=72+extra:
                require(not data["cancelled"], f"Repeated cancellation {f} {side}")
        if not show:
            continue
        if last is not None:
            transport+=min(predicted-last,100000000)
        last=predicted
        picked,row,view=selected[ordinal],frames[ordinal],views[ordinal]
        require(picked["xr"]["periodNs"]==str(period) and picked["xr"]["predictedNs"]==str(predicted)
                and int(row["xr_predicted_ns"])==int(view["xr_predicted_ns"])==predicted,
                f"Stale display prediction {f}")
        require(picked["frame"]==picked["presentation"]==int(row["frame"])==int(view["frame"])==ordinal
                and row["version"]==view["version"] and int(view["headset"])==1
                and abs(transport*1e-9-picked["transport"])<1e-9, f"Time or version drift {f}")
        require(picked["tick"]==int(row["tick"])==int(view["tick"])<=int((picked["transport"]+1e-9)*120),
                f"Non-causal simulation selection {f}")
        if not active:
            for side in ("left","right"):
                require(picked[side]["owner"]!="controller" and not picked[side]["grip"],
                        f"Lost input retained control {f} {side}")
        ordinal+=1
    require(any(p["right"]["pressed"] for p in polls[72+extra:80+extra]) and
            any(p["right"]["pressed"] for p in polls[81+extra:]), "Grip never recovered")
    require(fixed and [r["tick"] for r in fixed]==list(range(1,len(fixed)+1))
            and all(r["right"]["timestamp"]<=r["transport"]+1e-9 for r in fixed),
            "Invalid writer input order")
    size=160*96*4
    require(len(images)==128*size,"Missing released eye")
    pairs=[images[i:i+2*size] for i in range(0,len(images),2*size)]
    require(all(pair[:size]!=pair[size:] for pair in pairs) and all(a!=b for a,b in zip(pairs,pairs[1:])),
            "Stale or duplicated stereo image")
    return timing


def validate(out, sustained=False):
    extra=360 if sustained else 0
    text=(out/"run.log").read_text(encoding="utf8")
    require("simulation_clock=realtime display_clock=xr" in text and
            "Vulkan errors=0 warnings=0" in text and "dropped_events=0" in text, text[-1000:])
    device=[v for v in records(out/"device.jsonl") if v["type"]=="frame"]
    inputs=records(out/"input.jsonl")
    def table(name):
        with (out/name).open(encoding="utf-8-sig", newline="") as stream:
            return list(csv.DictReader(stream))
    frames,views=table("frames.csv"),table("views.csv")
    images=(out/"released.rgba").read_bytes()
    def check(data=images):
        return check_delivery(device, inputs, frames, views, data, extra)
    timing=check()
    stats=realtime.complete(frames, realtime.read_steps(out/"frames.csv.steps.csv"))
    require(stats["writer"]["published"]>=int(frames[-1]["tick"]) and not stats["inputFull"],
            "Incomplete simulation schedule")
    polls=[p for p in inputs if p["kind"]=="controller"]
    selected=[p for p in inputs if p["kind"]=="input"]
    # Old input journals do not carry display periods.
    legacy=[dict(p,xr={k:v for k,v in p["xr"].items() if k!="periodNs"})
            if p["kind"]=="input" else p for p in inputs]
    require("display" not in xr_timing.inspect(legacy), "Invented cadence for legacy recording")
    for row,key,value in [(device[80+extra],"restarted",False), (device[36],"layers",1),
                          (selected[12]["xr"],"periodNs","11111111"),
                          (selected[30]["xr"],"periodNs",13888889),
                          (selected[34],"transport",.8), (views[40],"version","0"),
                          (polls[24]["right"],"cancelled",False), (polls[61]["left"],"grip",True)]:
        old=row[key]
        try:
            row[key]=value
            check()
        except ValueError:
            pass
        else:
            raise ValueError(f"Accepted corrupt {key}")
        finally:
            row[key]=old
    try:
        check(images[:-1])
    except ValueError:
        pass
    else:
        raise ValueError("Accepted truncated eyes")
    return {"transitions":timing["display"], "counts":timing["counts"], "stereoLayers":128,
            "writer":stats["writer"]["schedule"]["counts"], "host":timing["host"],
            "negativeControls":9}


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--player",type=Path)
    parser.add_argument("--runtime",type=Path)
    parser.add_argument("--output",type=Path)
    parser.add_argument("--verify",action="store_true")
    parser.add_argument("--sustained",action="store_true",help="Add five seconds of no visible layers")
    args=parser.parse_args()
    if args.verify:
        if not args.output:
            parser.error("--verify requires --output")
        proof=validate(args.output,args.sustained)
        require(json.loads((args.output/"proof.json").read_text(encoding="utf8"))==proof, "Changed proof")
    else:
        if not args.player or not args.runtime:
            parser.error("Expected --player and --runtime")
        with TemporaryDirectory(prefix="studio-cadence-") as tmp:
            out=args.output.resolve() if args.output else Path(tmp)/"run"
            play(args.player.resolve(),args.runtime.resolve(),out,args.sustained)
            proof=validate(out,args.sustained)
            (out/"proof.json").write_text(json.dumps(proof,indent=2,allow_nan=False)+"\n",encoding="utf8")
    print(proof["counts"],proof["transitions"],proof["writer"])
