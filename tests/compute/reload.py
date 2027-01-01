"""Exercise cold admission failures and world replacement on live GPU input."""
import argparse
import copy
import csv
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import threading
from presentation import build
from playback import ROOT, TESTS, require, run


def exercise(player, node, output):
    def make(n, capacity):
        settings = output / "settings.json"
        settings.write_text(json.dumps(dict(rows=n, capacity=capacity, sample="presented")), encoding="utf8")
        dest = output / f"source-{n}-{capacity}.ir.json"
        run(node, ROOT/"authoring/build.mjs", TESTS/"physical.ts", "--out", dest,
            "--asset", "settings="+str(settings))
        return json.loads(dest.read_bytes())

    small, large, resized = make(1, 65), make(65, 65), make(1, 1)
    require(small["compute"]==large["compute"], "World and pipeline changes must be separable")
    damaged, missing, reflection, uninitialized = (copy.deepcopy(large) for _ in range(4))
    step = damaged["compute"]["steps"][1]
    modules = output / ".studio/compute"
    shutil.copyfile(modules/(step["module"]+".spv"), modules/("0"*64+".spv"))
    step["module"] = "0"*64
    corrupt_block = copy.deepcopy(large)
    corrupt_block["compute"]["buffers"][0]["blob"] = dict(sha256="0"*64, wordCount=3)
    (modules/("0"*64+".bin")).write_bytes(bytes(12))
    missing["compute"]["steps"][1]["ports"][0]["publication"] = dict(
        source="physics.fluid", format="position.inverseMass.v1", stride=16)
    reflection["compute"]["steps"][1]["threads"]["x"] = 7
    uninitialized["compute"]["steps"].pop(0)
    # Reuse the program with two world sizes and force a different compute
    # layout. Rejections exercise worker decode and owner-side preflight.
    changes = [(damaged, "Damaged shader module"), (large, None),
               (corrupt_block, "Damaged word file"),
               (missing, "required physics channel is disabled"), (small, None),
               (reflection, "Workgroup size mismatch"), (resized, None),
               (uninitialized, "before initialization"), (large, None)]
    # Exercise the display kernel as part of the same watch transaction.
    # Redeclaring the embedded preset preserves the writer. Explicitly
    # disabling and enabling pair history changes its reader guarantee.
    preset = build(node, output, "default", 65)
    explicit = copy.deepcopy(preset)
    off = build(node, output, "off", 65)
    ease = build(node, output, "ease", 65)
    subset = build(node, output, "rigid", 65)
    bad_layout, bad_header, bad_module = (copy.deepcopy(ease) for _ in range(3))
    bad_layout["presentation"]["transform"]["streams"][0]["format"] = "missing.v1"
    bad_header["presentation"]["transform"]["streams"][0]["headerRecords"] = 9
    bad_module["presentation"]["transform"]["module"] = "0"*64
    # Stage a joint compute and temporal change, then switch back. Reject
    # one malformed combination before either section becomes visible.
    combined = dict(preset, compute=make(65, 128)["compute"])
    invalid = copy.deepcopy(combined)
    invalid["compute"]["steps"].pop(0)
    changes.extend([(explicit,None),(off,None),(preset,None),(bad_layout,"Unresolved temporal publication"),
                    (ease,None),(bad_header,"temporal header"),(bad_module,"Damaged shader module"),
                    (subset,None),(invalid,"before initialization"),(combined,None),(subset,None)])
    running = output/"running.ir.json"
    metrics = output/"metrics.csv"
    # Leave enough display frames for all twenty file observation intervals.
    frames = 2560
    running.write_text(json.dumps(small), encoding="utf8")
    base = [str(player), "--program", str(running), "--headless", "--validate", "--no-capture",
            "--interpolate-physics", "--workers", "4", "--parallel-frame", "--fps", "90",
            "--rate", "120", "--size", "448x252", "--shadow", "256"]
    command = [*base, "--watch", "--profile", "--frames", str(frames), "--metrics", str(metrics),
               "--shot", str(output/"active.png")]

    def publish(index):
        if index >= len(changes):
            return
        tmp = running.with_suffix(".next")
        tmp.write_text(json.dumps(changes[index][0]), encoding="utf8")
        tmp.replace(running)

    epoch, index = 1, 0
    cuts, swaps = [], []
    with (output/"console.log").open("w", encoding="utf8") as log, subprocess.Popen(
            command, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            encoding="utf8", errors="replace", env={**os.environ, "STUDIO_GPU_TRACE": "1"}) as child:
        watchdog = threading.Timer(150, child.kill)
        watchdog.start()
        try:
            for line in child.stdout:
                log.write(line)
                if line.startswith("start extent="):
                    publish(0)
                elif line.startswith("Kept previous program."):
                    why = changes[index][1]
                    require(why and why in line, f"Edit {index+1} unexpected rejection {line}")
                    index += 1
                    publish(index)
                elif line.startswith("reload="):
                    report = dict(re.findall(r"(\w+)=([^ ]+)", line.strip()))
                    doc = changes[index][0]
                    compute = doc is resized or doc is combined or (doc is subset and changes[index-1][0] is combined)
                    sampling = any(doc is plan for plan in (ease, subset, combined))
                    unchanged = compute or sampling or doc is explicit
                    require(bool(int(report["sampling"]))==sampling and bool(int(report["compute"]))==compute and
                            bool(int(report["reused"]))==(doc is explicit), "Wrong reload path "+line)
                    epoch += int(not unchanged)
                    require(changes[index][1] is None and int(report["reload"])==index+1 and
                            int(report["epoch"])==epoch, "Stale or extra publication "+line)
                    (swaps if unchanged else cuts).append(int(report["frame"]))
                    index += 1
                    publish(index)
            require(child.wait()==0, "Player failed")
        except BaseException:
            if child.poll() is None:
                child.kill()
            raise
        finally:
            watchdog.cancel()
    trace = (output/"console.log").read_text(encoding="utf8")
    require(index==len(changes) and len(cuts)==5 and len(swaps)==6 and
            cuts[1]<swaps[0]<cuts[2]<swaps[1]<cuts[3]<cuts[4]<swaps[2], f"Incomplete watcher edits {index}")
    require(trace.count("world_install ")==len(cuts)+1 and trace.count("gpu_compute_rebind ")==1,
            "Unexpected world or compute rebuild")
    require("Vulkan errors=0 warnings=0" in trace, "Validation diagnostics")
    require(trace.count("submissions=1 draws=")==frames, "Lost presentation or duplicate submission")
    results = re.findall(r"gpu_geometry frame=(\d+) uploads=(\d+) peak_bytes=(\d+) readback_bytes=(\d+)", trace)
    require(len(results)==frames and all(int(v[1])==int(v[3])==0 for v in results),
            "Unexpected transfer during live edit")
    with metrics.open(encoding="utf-8-sig", newline="") as source:
        rows = list(csv.DictReader(source))
    require(len(rows)==frames and cuts==sorted(set(cuts)) and cuts[-1]<frames-1, "Missing frames or invalid cuts")
    first, revision = 0, 1
    for i, row in enumerate(rows):
        if i in cuts:
            revision += 1
            first = i
        require(int(row["version"])==((revision<<40) | i) and int(row["tick"])==(i-first)*120//90,
                f"Epoch or clock drift at {i}")
        require(row["presented"]=="1" and row["host_steps"]=="0", f"Host fallback or dropped frame at {i}")
    # Compare both layers after the last edit against an independent clean run
    # with the same program, step count and animation clock.
    run(*base, "--frames", frames-cuts[-1], "--shot", output/"fresh.png")
    for eye in ("", "-right"):
        require((output/("active"+eye+".png")).read_bytes()==(output/("fresh"+eye+".png")).read_bytes(),
                "Stale geometry or incorrect time after reload")
    print("Live cuts", cuts, "graph edits preserving time", swaps, "nine rejected edits, fresh stereo matches")


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--player", type=Path, required=True)
    p.add_argument("--node", default=shutil.which("node"))
    p.add_argument("--output", type=Path)
    args = p.parse_args()
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
        exercise(args.player.resolve(), args.node, args.output.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="physical-reload-") as tmp:
            exercise(args.player.resolve(), args.node, Path(tmp))
