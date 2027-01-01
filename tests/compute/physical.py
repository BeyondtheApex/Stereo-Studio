"""Exact CPU reference for native physical publications consumed by Slang."""
import argparse
import copy
import csv
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import tempfile

from playback import ROOT, TESTS, require, run


def reference(spec, rows, capacity, tick=0, fraction=0., include=None):
    # Tick zero follows the mandatory Direct startup step (Physics::createScene).
    # Initial velocity is zero. These boxes are out of contact. Evaluate
    # gravity, unconstrained linear damping and integration at 120 Hz on CPU.
    def f32(x):
        return struct.unpack("<f", struct.pack("<f", x))[0]
    dt = f32(1/120)
    gravity = f32(f32(-9.81)*dt)
    decay = f32(1 - f32(f32(.12)*dt))

    def height(y):
        velocity = 0.
        for _ in range(tick+1):
            velocity = f32(f32(velocity+gravity)*decay)
            y = f32(y+f32(velocity*dt))
        velocity = f32(f32(velocity+gravity)*decay)
        upper = f32(y+f32(velocity*dt))
        return f32(y+f32(fraction*(upper-y)))
    doc = copy.deepcopy(spec)
    selected = [i for i in range(rows) if include is None or include(i)]
    if not selected or rows > capacity:
        doc.pop("compute")
        return doc
    plan = doc["compute"]
    vertices = next(b for b in plan["buffers"] if b["name"]=="vertices")
    vertices.update(capacity=3*len(selected), length=3*len(selected))
    source = copy.deepcopy(vertices)
    words = []
    r = .125 if capacity <= 4 else 1/128
    for i in selected:
        x = ((i+16) % 32 - 16) / 32 - .125
        y = height(1.5 - (i // 32) / 64)
        for dx, dy in ((-r, -.5*r), (r, -.5*r), (0, .5*r)):
            raw = struct.pack("<16f", x+dx, y+dy, 1., 0., 0., 0., 1., 0.,
                              1., 0., 0., 1., .125, .875, .25, .625)
            words.extend(struct.unpack("<16I", raw))
    source.update(name="source", life="static", words=words)
    plan["buffers"] = [source, vertices]
    region = dict(resource=vertices["name"], offset=0, bytes=4*len(words))
    plan["steps"] = [dict(op="copy", name="publish", target=region,
                          source=dict(region, resource=source["name"]))]
    plan["draws"] = [dict(name="reference", vertices=region)]
    return doc


def retired_push(spec, folder):
    # Keep bytecode and bindings intact, but advertise the retired position
    # offset instead of the count. Rehash so admission reaches SPIR-V reflection.
    altered = copy.deepcopy(spec)
    kernel = altered["compute"]["steps"][1]
    modules = folder / ".studio/compute"
    data = bytearray((modules / (kernel["module"]+".spv")).read_bytes())
    old = b"studioInput0Count".ljust(20,b"\0")
    name = data.index(old)
    opcode, words = struct.unpack_from("<HH", data, name-12)
    require((opcode,words)==(6,8), "Expected OpMemberName for publication count")
    data[name:name+len(old)] = b"studioPhysics0Position".ljust(24,b"\0")
    struct.pack_into("<H", data, name-10, words+1)
    kernel["module"] = hashlib.sha256(data).hexdigest()
    (modules / (kernel["module"]+".spv")).write_bytes(data)
    return altered


def exercise(player, node, folder):
    def build(name, rows, capacity, sample="presented", channel="rigid"):
        settings = folder / "settings.json"
        settings.write_text(json.dumps(dict(rows=rows, capacity=capacity, sample=sample, channel=channel)), encoding="utf8")
        program = folder / (name+".ir.json")
        run(node, ROOT / "authoring/build.mjs", TESTS / "physical.ts", "--out", program,
            "--asset", "settings="+str(settings))
        return json.loads(program.read_bytes())

    def play(name, spec, *flags, frames=1, reject=None, interactive=False):
        program = folder / (name+".ir.json")
        program.write_text(json.dumps(spec), encoding="utf8")
        table = folder / (name+".csv")
        shot = folder / (name+".png")
        log = run(player, "--program", program, "--headless", "--frames", frames, "--validate",
                  "--fps", 90, "--rate", 120, "--metrics", table, "--size", "768x432",
                  "--shadow", 256, "--no-capture", "--shot", shot, *flags, reject=reject,
                  env={**os.environ, "STUDIO_GPU_TRACE": "1"})
        (folder / (name+".log")).write_text(log, encoding="utf8")
        if reject:
            require(not shot.exists(), "Rejected port submitted a frame")
            return
        require("Vulkan errors=0 warnings=0" in log, log)
        require(log.count("submissions=1 draws=")==frames, "Unexpected rendering submissions")
        with table.open(encoding="utf8") as source:
            metrics = list(csv.DictReader(source))
        require(len(metrics)==frames and all(r["presented"]=="1" for r in metrics), log)
        # "valid" reports the host contact sample. The device path leaves it
        # explicitly unavailable so that no full pose is read back to the CPU.
        require(all(r["valid"] == ("1" if int(r["contacts_sampled"]) else "-1") for r in metrics), log)
        if interactive:
            # Zero custom rows require studio's interactive prop as a producer.
            require("publication=interactive" in log and all(r["device_steps"]=="0" for r in metrics)
                    and sum(int(r["host_steps"]) for r in metrics)>0, "Expected interactive stepping")
        elif frames > 1:
            require("publication=device" in log and all(r["host_steps"]=="0" for r in metrics)
                    and sum(int(r["device_steps"]) for r in metrics)>0, "Expected device-only stepping")
        if "compute" in spec:
            updates = re.findall(r"gpu_geometry frame=(\d+) uploads=(\d+) peak_bytes=(\d+) readback_bytes=(\d+)", log)
            require(len(updates)==frames and all(int(x[-1])==0 for x in updates), log)
            if spec["compute"]["steps"][0]["op"] != "copy":
                require(all(int(x[1])==0 for x in updates), "Geometry unexpectedly used host upload")
        return shot.read_bytes(), (folder / (name+"-right.png")).read_bytes()

    for rows, capacity in [(0, 4), (1, 1), (3, 4), (65, 64), (65, 65), (1025, 1025)]:
        name = f"rigid_{rows}_{capacity}"
        spec = build(name, rows, capacity)
        gpu = play(name, spec, "--prewarm-frames")
        cpu = play(name+"_cpu", reference(spec, rows, capacity))
        require(gpu==cpu, f"Initial physics rows, mesh or indirect command differ for {name}")
        if 0 < rows <= capacity:
            base = dict(spec)
            base.pop("compute")
            no_draw = play(name+"_empty", base)
            require(all(x!=y for x, y in zip(gpu, no_draw)), f"Invisible probe {name}")
        print(name, "both layers match", flush=True)

    # A fixed pair of disjoint x intervals validates multi-view union and
    # stable compaction independently of the real display projections.
    def included(i):
        return 2 <= abs((i+16)%32-16-4) <= 8
    for rows, limit in [(0,4),(1,1),(65,65),(65,1),(1025,1025)]:
        name=f"compact_{rows}_{limit}"
        settings=folder/"settings.json"
        settings.write_text(json.dumps(dict(rows=rows,capacity=max(rows,1),sample="presented")),encoding="utf8")
        maximum=folder/"capacity.txt"
        maximum.write_text(str(limit),encoding="ascii")
        output=folder/(name+".ir.json")
        run(node,ROOT/"authoring/build.mjs",TESTS/"physical_visibility.ts","--out",output,
            "--asset","settings="+str(settings),"--asset","visibleCapacity="+str(maximum))
        doc=json.loads(output.read_bytes())
        flags=("--interpolate-physics",)
        gpu=play(name,doc,*flags,frames=11,interactive=rows==0)
        fits=sum(map(included,range(rows)))<=limit
        cpu=reference(doc,rows,max(1,rows),12,1/3,include=lambda i:fits and included(i))
        require(gpu==play(name+"_cpu",cpu,*flags,frames=11,interactive=rows==0),"Compacted physical geometry differs for "+name)
        if rows and limit==rows:
            padded=copy.deepcopy(doc)
            pack=padded["compute"]["steps"][-1]
            require(pack["name"]=="pack" and pack["params"]==[limit,0],"Expected count parameters")
            pack["params"][1]=1
            control=play(f"padded_{rows}_{limit}",padded,*flags,frames=11)
            require(gpu==control,"Empty batch slots changed the visible result")
        if fits and rows>1:
            plain=reference(doc,rows,rows,12,1/3)
            require(all(a!=b for a,b in zip(gpu,play(name+"_all",plain,*flags,frames=11))),"Ineffective culling")
        print(name,"physics, indirect compute, stable union, GPU draw count and both eyes passed",flush=True)

    # Interpolated display is one simulation period behind. At 10/90 s it
    # consumes the interval from tick 12 to 13. At startup it holds current.
    doc = build("sample", 1, 1)
    names = ("previousOrCurrent", "presented", "current")
    samples = {s: doc if s == "presented" else build("sample_"+s, 1, 1, sample=s) for s in names}
    for name, d in samples.items():
        for kernel in d["compute"]["steps"][1:]:
            port = kernel["ports"][0]
            source = "physics.rigid" + ("" if name == "current" else "." + name)
            require("physics" not in port and port["publication"] ==
                    dict(source=source, format="pose.transform.v1", stride=28), "Invalid solver publication")
    def at(source):
        return samples[source]
    for sample in names:
        actual = play("held_"+sample, at(sample), "--interpolate-physics", frames=1)
        require(actual==play("raw_"+sample, at(sample), frames=1), "Inconsistent initial sample")
    interpolated = [play("blend_"+s, at(s), "--interpolate-physics", frames=11) for s in names]
    require(len(set(interpolated))==3, "Previous, presented and current were not distinct")
    # Freeze the camera/animation clock at the same 11th display frame in
    # all comparisons. An earlier frame also changes unrelated animation.
    for image, key, tick, fract in zip(interpolated, names, (12, 12, 13), (0., 1/3, 0.)):
        expected = reference(doc, 1, 1, tick, fract)
        require(image==play("cpu_"+key, expected, "--interpolate-physics", frames=11),
                "Unexpected endpoint or interpolation for "+key)
    require(play("pipeline", doc, "--pipeline-simulation", "--interpolate-physics", frames=11)
            == interpolated[1], "Pipeline consumed a different publication")

    # Validate the two other native producer formats without reading a count
    # from the device. The same shader must draw at exact capacity, then the
    # draw guard must reject the batch if its window is one row shorter.
    for kind, count, enabled in [("deformable", 143, "--pad"), ("fluid", 414, "--fluid")]:
        scaled = build("channels_"+kind, 1, 1025, channel=kind)
        plan = scaled["compute"]
        play(kind+"_disabled", scaled, reject="required physics channel is disabled")
        baseline = dict(scaled)
        baseline.pop("compute")
        absent = play(kind+"_empty", baseline, enabled)
        window = plan["draws"][0]["vertices"]
        triangle = 3*plan['buffers'][-1]['stride']
        window["bytes"] = count*triangle
        visible = play(kind+"_full", scaled, enabled)
        require(all(a!=b for a, b in zip(visible, absent)), kind+" draw missing")
        window["bytes"] -= triangle
        require(play(kind+"_short", scaled, enabled)==absent, kind+" count or guard mismatch")
        window["bytes"] += triangle
        live = play(kind+"_live", scaled, enabled, "--interpolate-physics", frames=11)
        require(live==play(kind+"_pipe", scaled, enabled, "--interpolate-physics",
                           "--pipeline-simulation", frames=11), kind+" pipeline differs")
        print(kind, "count and pipeline verified", flush=True)

    for name, why, change in [
        ("write", "read.only registered publication", lambda p: p.update(access="write")),
        ("two", "exactly one storage source", lambda p: p.update(region=dict(resource="vertices", offset=0, bytes=64))),
        ("missing", "exactly one storage source", lambda p: p.pop("publication")),
        ("unknown", "Unknown publication", lambda p: p["publication"].update(source="unknown.poses")),
        ("format", "Wrong record format", lambda p: p["publication"].update(format="wrong.layout")),
        ("stride", "Wrong record stride", lambda p: p["publication"].update(stride=16)),
        ("retired", r"Unknown field in StoragePort at compute\.steps\[1\]\.ports\[0\]\.physics",
         lambda p: (p.pop("publication"), p.update(physics=dict(channel="rigid", sample="current")))),
    ]:
        invalid = copy.deepcopy(doc)
        change(invalid["compute"]["steps"][1]["ports"][0])
        play("reject_"+name, invalid, reject=why)
    play("retired_position", retired_push(doc, folder), reject="Published parameter contract mismatch")
    print("GPU publications, indirect dispatch and draw, interpolation and negative controls passed")


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--node", default=shutil.which("node"))
    p.add_argument("--player", type=Path, required=True)
    p.add_argument("--output", type=Path)
    args = p.parse_args()
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
        exercise(args.player.resolve(), args.node, args.output.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="physical-") as folder:
            exercise(args.player.resolve(), args.node, Path(folder))
