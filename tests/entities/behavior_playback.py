"""Compare TS event commands with independent property curves in the native studio player."""
import argparse
import copy
import csv
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def require(ok, message):
    if not ok:
        raise AssertionError(message)


def call(*args, error=None):
    step = subprocess.run(list(map(str, args)), cwd=ROOT, timeout=90, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          encoding="utf8", errors="replace")
    if error is None:
        require(step.returncode == 0, f"{args} failed ({step.returncode})\n{step.stdout}")
    else:
        require(step.returncode != 0 and re.search(error, step.stdout, re.I) and
                "start extent=" not in step.stdout, f"Missing admission error {error}\n"+step.stdout)
    return step.stdout


def write(path, source):
    path.write_text(json.dumps(source, indent=2)+"\n", encoding="utf8")
    return path


def reference(program):
    ir = copy.deepcopy(program)
    del ir["behaviors"]
    # Hand-written times and values. No access to the rule slots or action indices.
    def track(name, a, b):
        keys = [{"t":t, "value":v, "ease":"step"} for t, v in ((0,a),(.1,b),(.3,a))]
        return {"target":name, "keys":keys}
    ir["tracks"] = [track("actor.yaw", 0, .23), track("camera.yaw", -.13, .18),
                    track("light.power", 3.4, 1.25)]
    ir["cast"]["roles"][0]["tracks"] = [track("actor.feet",[.55,0,-.12],[-.55,0,-.12])]
    return ir


def table(path):
    with path.open(encoding="utf-8-sig",newline="") as source:
        return list(csv.DictReader(source))


def load(player, ir, folder, frames, workers, *flags, hz=90):
    folder.mkdir()
    actors, events, views = [folder/name for name in ("actors.csv","events.jsonl","views.csv")]
    metrics = folder/"frames.csv"
    args = ["--program",ir,"--headless","--validate","--no-capture","--size","256x144","--shadow",256,
            "--frames",frames,"--workers",workers,"--rate",120,"--fps",hz,"--sequence",folder/"images",
            "--every",1,"--actors",actors,"--events",events,"--views",views,"--metrics",metrics]
    if workers:
        args.append("--parallel-frame")
    log = call(player, *args, *flags)
    (folder/"playback.log").write_text(log, encoding="utf8")
    require("Vulkan errors=0 warnings=0" in log and "dropped_events=0" in log,log)
    samples = table(metrics)
    require(len(samples)==frames and len(table(actors))==2*frames, "Unexpected actor or frame count")
    images = {str(p.relative_to(folder)):hashlib.sha256(p.read_bytes()).hexdigest()
              for p in sorted((folder/"images").rglob("*.png"))}
    require(len(images)==2*frames, f"Missing stereo outputs {len(images)}/{2*frames}")
    require(all(row["presented"]=="1" for row in samples),"Missing display sample")
    records = [json.loads(line) for line in events.read_text(encoding="utf8").splitlines()]
    result = dict(actors=actors.read_bytes(), views=views.read_bytes(), images=images,
                  ticks=[r["tick"] for r in samples])
    return result,records


def check_commands(records, expected):
    markers = [r for r in records if r["type"]=="marker"]
    actual = [(r["frame"],r["tick"],r["name"],r["commands"]) for r in markers]
    require(actual==expected and all(r["result"]=="applied" for r in markers),f"Marker receipts {actual}")
    require([r["serial"] for r in records]==list(range(1,1+len(records))),"Replayed or missing sequence")
    for record in records:
        if record["type"]!="marker":
            require(record["commands"]==0 and record["result"]=="unmatched","Unexpected action")


def contact(player, ir, folder, cpu=False):
    # Use studio's existing deterministic grab/release and a real camera consumer.
    # Only a physics edge can issue this request. Replaying the values for
    # several frames must not keep taking photos.
    folder.mkdir()
    plan = copy.deepcopy(ir)
    guest = plan["behaviors"]["rules"][0]["actions"][1]
    plan["behaviors"]["rules"] = [
        {"when":{"event":"grab"}, "actions":[guest,{"op":"capture"}]},
        {"when":{"event":"release","cancelled":False},
         "actions":[{"op":"restore","target":guest["target"]}]}
    ]
    plan["sequence"]["markers"] = []
    source = write(folder/"edge.ir.json",plan)
    events = folder/"events.jsonl"
    actors = folder/"actors.csv"
    frames = folder/"frames.csv"
    photos = folder/"photos"
    flags = ["--cpu"] if cpu else ["--pipeline-simulation","--parallel-frame"]
    log = call(player,"--program",source,"--headless","--validate","--frames",222,
               "--size","256x144","--shadow",256,"--fps",90,"--rate",120,"--workers",4,
               "--events",events,"--actors",actors,"--metrics",frames,
               "--capture",photos,"--exact",*flags)
    (folder/"playback.log").write_text(log, encoding="utf8")
    require("Vulkan errors=0 warnings=0" in log and "dropped_events=0" in log,log)
    edges = [e for e in map(json.loads,events.read_text(encoding="utf8").splitlines()) if e["commands"]]
    require([(r["type"],r["commands"]) for r in edges]==[("grab",2),("release",1)],f"Edges {edges}")
    require("camera_clock requests=2 periodic=0 key_presses=0 actions=1" in log and
            "photos submitted=2 written=2 dropped=0 failed=0" in log,"One-shot camera failed")
    require(all(e["firstInputTick"]==e["tick"]+1 and e["sampleTick"]>=e["tick"] for e in edges),
            f"Solver response applied retroactively {edges}")
    visible = [i for i,r in enumerate(table(frames)) if int(r["photo"])]
    require(visible==[edges[0]["frame"],221],f"Capture frame mismatch {visible}")
    guest_rows = [r for r in table(actors) if r["name"]=="guest"]
    require(len(guest_rows)==222,"Guest pose count")
    for i,row in enumerate(guest_rows):
        moved = edges[0]["frame"]<=i<edges[1]["frame"]
        require((float(row["eyes_x"])<0)==moved,f"Guest switched on wrong frame {i}")
    print("CPU" if cpu else "Direct","physical interaction",[(e["frame"],e["tick"]) for e in edges])


def fixed_input_clock(player, node, folder):
    folder.mkdir()
    source = folder/"clock.ir.json"
    call(node, ROOT/"authoring/build.mjs","--out",source,ROOT/"tests/entities/behavior_clock.ts")
    for hz,frames,expected,flags in (
            (15,4,[(0,1,8),(1,2,8)],["--pipeline-simulation","--parallel-frame"]),
            (240,12,[(0,1,0),(1,2,1)],[])):
        inputs,events = [folder/f"{hz}-{name}.jsonl" for name in ("inputs","events")]
        log = call(player,"--program",source,"--headless","--no-capture","--validate",
                   "--size","256x144","--shadow",256,"--fps",hz,"--rate",120,
                   "--input-log",inputs,"--events",events,"--frames",frames,"--workers",4,*flags)
        require("Vulkan errors=0 warnings=0" in log and "dropped_events=0" in log,log)
        raw = [json.loads(line) for line in inputs.read_text(encoding="utf8").splitlines()]
        fixed = [i for i in raw if i["kind"]=="fixed_input"]
        selected = [i for i in raw if i["kind"]=="input"]
        require([i["tick"] for i in fixed]==list(range(1,(frames-1)*120//hz+1)) and
                [i["tick"] for i in fixed if i["right"]["grip"]]==[1],f"Fixed grip pulse at {hz} Hz")
        require(len(selected)==frames and [i["frame"] for i in selected if i["right"]["grip"]]==
                ([] if hz==15 else [1,2]),f"Presentation grip pulse at {hz} Hz")
        cues = [e for e in map(json.loads,events.read_text(encoding="utf8").splitlines()) if e["type"]=="marker"]
        timing = [(e["tick"],e.get("firstInputTick"),e.get("sampleTick")) for e in cues]
        require(timing==expected,f"Misreported command timing at {hz} Hz {timing}")


def reload_rules(player, ir, folder):
    from asset_reload import watch
    folder.mkdir()
    program = copy.deepcopy(ir)
    program["sequence"]["markers"][0]["at"] = 0
    path = write(folder/"live.ir.json",program)
    bad = copy.deepcopy(program)
    bad["behaviors"]["rules"][0]["actions"][1]["target"]["actor"] = "missing"
    invalid = copy.deepcopy(program)
    invalid["behaviors"]["rules"][0]["actions"][0]["target"]["property"] = 4000000000
    stage = copy.deepcopy(program)
    first = stage["behaviors"]["rules"][0]
    first["actions"] = [first["actions"][2]]
    stage["behaviors"]["rules"] = [first]
    plain = copy.deepcopy(program)
    del plain["behaviors"]
    changes = [(bad,"unknown property receiver"),(stage,None),(invalid,"invalid property ID"),
               (plain,None),(program,None)]
    actors, events = folder/"actors.csv", folder/"events.jsonl"
    frames = 4096
    cmd = [str(player),"--program",str(path),"--headless","--watch","--paused","--no-capture","--validate",
           "--size","256x144","--shadow","256","--frames",str(frames),"--workers","4","--parallel-frame",
           "--actors",str(actors),"--events",str(events)]
    _, reports = watch(cmd,folder,[(path,json.dumps(v).encode(),msg) for v,msg in changes], preserve_metadata=False)
    cuts = [0,*[int(r["frame"]) for r in reports]]
    require(len(cuts)==4 and cuts==sorted(set(cuts)) and cuts[-1]<frames, "Missing world changes")
    receipts = [r for r in map(json.loads,events.read_text(encoding="utf8").splitlines()) if r["type"]=="marker"]
    require([(r["epoch"],r["frame"],r.get("commands")) for r in receipts]==
            [(i+1,frame,n) for i,(frame,n) in enumerate(zip(cuts,(5,1,None,5),strict=True))],
            f"Stale or repeated marker after admission {receipts}")
    guest = [r for r in table(actors) if r["name"]=="guest"]
    require(len(guest)==frames,"Incomplete guest samples")
    for i,row in enumerate(guest):
        epoch = sum(t<=i for t in cuts)
        require(int(row["epoch"])==epoch and int(row["tick"])==0 and
                (float(row["eyes_x"])<0)==(epoch in (1,4)), f"Stale behavior mapping at frame {i}")


def test(player, node, folder):
    source = folder/"behavior.ir.json"
    tool = (node, ROOT/"authoring/build.mjs")
    call(*tool, "--out", source, ROOT/"tests/entities/behaviors.ts")
    ir = json.loads(source.read_text(encoding="utf8"))
    curves = write(folder/"curves.ir.json",reference(ir))
    call(*tool,"--verify",curves)
    expected = [(9,12,"set",5),(27,36,"clear",4)]
    baseline,_ = load(player,curves,folder/"curves",36,0)
    # Check the reference actually moves both the camera and the guest.
    actor_rows = table(folder/"curves"/"actors.csv")
    xs = [float(r["eyes_x"]) for r in actor_rows if r["name"]=="guest"]
    require(len(xs)==36 and xs[8]-xs[9]>.8 and xs[27]-xs[26]>.8,"Guest never moved or failed to return")
    for name,workers,flags in (("serial",0,()),("parallel",4,()),("pipeline",4,("--pipeline-simulation",))):
        result,events = load(player,source,folder/name,36,workers,*flags)
        check_commands(events,expected)
        diff = [k for k in baseline if baseline[k]!=result[k]]
        require(not diff,f"{name} differs from curves in {diff}")
    for hz, n, pattern in [(15,7,[(2,12,"set",5),(5,36,"clear",4)]),
                            (240,80,[(24,12,"set",5),(72,36,"clear",4)])]:
        actual,events = load(player,source,folder/f"rate-{hz}",n,4,hz=hz)
        check_commands(events,pattern)
        ticks = [int(t) for t in actual["ticks"]]
        require(ticks==[i*120//hz for i in range(n)],f"Unexpected fixed steps at {hz} Hz")
    paused,events = load(player,source,folder/"paused",7,4,"--time",.2,"--paused")
    check_commands(events,[(0,12,"set",5)])
    require(paused["ticks"]==["24"]*7,"Paused simulation advanced")
    fixed_input_clock(player,node,folder/"clock")
    reload_rules(player,ir,folder/"watch")
    for cpu in (False,True):
        contact(player,ir,folder/("cpu" if cpu else "direct"),cpu)
    for name, value, diagnostic in [("missing","absent","unknown property receiver"),
                                    ("foreign",None,"unexpected actor on stage property")]:
        invalid = copy.deepcopy(ir)
        edits = invalid["behaviors"]["rules"][0]["actions"]
        edits[1 if value else 2]["target"]["actor"] = value or "guest"
        target = write(folder/(name+".ir.json"),invalid)
        call(player,"--program",target,"--headless","--frames","1","--no-capture",
             error="behaviors/rules/0/actions/.*"+diagnostic)
    print("Curve reference, serial, parallel, pipelined, multiple and zero steps, pause, seek and rejection passed")


if __name__=="__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--player",type=Path,required=True)
    parser.add_argument("--node",default="node")
    parser.add_argument("--output",type=Path)
    args = parser.parse_args()
    if args.output:
        args.output.mkdir(parents=True,exist_ok=False)
        test(args.player.resolve(),args.node,args.output.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="behaviors-") as tmp:
            test(args.player.resolve(),args.node,Path(tmp))
