"""Admission and differential stereo checks for authored temporal work."""
from __future__ import annotations
import argparse
import copy
import csv
import json
import os
from pathlib import Path
import re
import shutil
import tempfile
import sys

from physical import reference
from playback import ROOT, TESTS, require, run

sys.path.insert(0,str(ROOT/"tools"))
from bench import check_publication, sampling_policy, stats


def build(node, folder, mode, rows=1):
    name = f"sampling-{mode}-{rows}"
    settings = folder/(name+".json")
    settings.write_text(json.dumps(dict(rows=rows, capacity=rows, mode=mode, sample="presented")))
    doc = folder/(name+".ir.json")
    run(node, ROOT/"authoring/build.mjs", TESTS/"presentation.ts", "--out", doc,
        "--asset", "settings="+str(settings))
    run(node, ROOT/"authoring/build.mjs", "--verify", doc)
    return json.loads(doc.read_bytes())


def exercise(player, node, folder):
    modes = ("default", "ease", "off", "rigid", "fluid")
    programs = {mode:build(node, folder, mode) for mode in modes}
    preset, ease, off, rigid, fluid = programs.values()
    require(all(d["world"] == preset["world"] and d["compute"] == preset["compute"]
                for d in programs.values()), "Time sampling changed the input workload")
    logs, tables = {}, {}

    def play(label, doc, *switches, frames=11, reject=None):
        program = folder/(label+".ir.json")
        program.write_text(json.dumps(doc), encoding="utf8")
        table = folder/(label+".csv")
        shot = folder/(label+".png")
        log = run(player, "--headless", "--program", program, "--no-capture", "--validate", "--profile",
                  "--fps", 90, "--rate", 120, "--frames", frames, "--shadow", 256,
                  "--size", "768x432", "--metrics", table, "--shot", shot, *switches,
                  env=dict(os.environ, STUDIO_GPU_TRACE="1", VK_LAYER_VALIDATE_SYNC="1"), reject=reject)
        (folder/(label+".log")).write_text(log, encoding="utf8")
        logs[label] = log
        if reject:
            require(not shot.exists() and "gpu_outputs frame=" not in log, "Invalid sampling submitted")
            return
        require("Vulkan errors=0 warnings=0" in log and log.count("submissions=1 draws=")==frames, log)
        with table.open(encoding="utf-8-sig") as f:
            samples = tables[label] = list(csv.DictReader(f))
        require(len(samples)==frames and all(r["presented"]=="1" and r["host_steps"]=="0" for r in samples),
                "Lost frames or host fallback")
        for i,row in enumerate(samples):
            check_publication(i,row,samples[i-1] if i else None,120)
        if "compute" in doc and doc["compute"]["steps"][0]["op"] != "copy":
            matches = re.findall(r"gpu_geometry frame=\d+ uploads=(\d+) peak_bytes=\d+ readback_bytes=(\d+) copied_bytes=(\d+)", log)
            require(matches == [("0","0","0")]*frames, "Unexpected upload, copy or host read")
        return shot.read_bytes(), (folder/(label+"-right.png")).read_bytes()

    def observed(label):
        return [(int(a), int(b)) for a,b in re.findall(r"gpu_sampling frame=\d+ groups=(\d+) descriptors=(\d+)", logs[label])]

    # Compare at one display time, including a second independent computation
    # of gravity and damping for the consumer. Keep the original raster stage.
    actual = {name:play(name, doc) for name,doc in programs.items()}
    for label,tick,fraction in [("default",12,1/3), ("ease",12,1/9), ("off",13,0)]:
        independent = reference(programs[label], 1, 1, tick, fraction)
        require(actual[label]==play(label+"_cpu", independent), label+" selected incorrect records")
    require(len({actual["default"],actual["ease"],actual["off"]})==3, "Ineffective phase control")
    require(actual["rigid"]==actual["default"] and actual["fluid"]==actual["off"], "Subset alias mismatch")
    require(not observed("off") and all(not g and not d for g,d in observed("fluid")), "Empty branch dispatched")
    for name,limit in [("rigid",3), ("default",9), ("ease",9)]:
        jobs = observed(name)
        # The startup publication is a cut. Tick 1 has no safe lower
        # endpoint. At tick 2 and every later frame the pair is continuous.
        versions = re.findall(r"gpu_sampling frame=(\d+) ", logs[name])
        require(versions==[r["version"] for r in tables[name] if int(r["tick"])>=2],
                "Sampled an early, stale or discontinuous pair")
        require(len(jobs)==9 and all(g==1 and d<=limit for g,d in jobs) and jobs[0][1]==limit,
                f"Missing history guard or invalid dispatch {name} {jobs}")

    legacy = copy.deepcopy(preset)
    del legacy["presentation"],legacy["contract"]
    require(actual["default"]==play("embedded", legacy, "--interpolate-physics"), "Baked preset diverged")
    require(actual["off"]==play("explicit_off", off, "--interpolate-physics"), "CLI masked authored bypass")
    require(actual["ease"]==play("pipelined", ease, "--pipeline-simulation"), "Pipeline changed phase")
    require(play("first", preset, frames=1)==play("firstRaw", off, frames=1)
            and not observed("first"), "First frame sampled uninitialized history")

    # A history-only consumer must not activate the transformation or retime
    # the scene. The lower input is still independently available.
    old = copy.deepcopy(off)
    for kernel in old["compute"]["steps"][1:]:
        kernel["ports"][0]["publication"]["source"] = "physics.rigid.previousOrCurrent"
    endpoint = play("old", old)
    require(endpoint==play("old_cpu", reference(old, 1, 1, 12, 0)) and endpoint!=actual["off"]
            and not observed("old"), "History without a display kernel failed")
    current = copy.deepcopy(ease)
    for kernel in current["compute"]["steps"][1:]:
        kernel["ports"][0]["publication"]["source"] = "physics.rigid"
    require(play("current", current)==play("current_cpu", reference(current,1,1,13,0)), "Current was overwritten")
    raw = play("waterOff", off, "--fluid")
    transformed = play("water", fluid, "--fluid")
    require(transformed!=raw and all(g==7 for g,_ in observed("water")) and len(observed("water"))==9,
            "Fluid selection or workgroup rounding failed")

    for label,width in [("default",140), ("ease",140), ("rigid",140), ("water",414*16),
                        ("off",0), ("old",0), ("fluid",0)]:
        for row in tables[label]:
            active = width and int(row["tick"])>=2
            require(int(row["sim_blend_output_bytes"]) == (width if active else 0)
                    and bool(int(row["sim_display_low"])) == bool(active),
                    label+" reported bytes for unselected or inactive streams")

    index = next(i for i,r in enumerate(tables["water"]) if int(r["sim_display_low"]))
    water = tables["water"][index]
    for mask in (0,1,2,5,8):
        try:
            check_publication(index,dict(water,sim_blend_channels=str(mask)),tables["water"][index-1],120)
        except ValueError:
            continue
        raise AssertionError(f"Invalid selected channel mask accepted {mask}")

    # Run the actual headless benchmark separately. Its no-readback rule
    # must still reject the deliberate final stereo capture in play().
    for label, steps, count, width in [("off",10,0,0), ("old",13,0,0),
                                       ("default",13,9,140), ("water",13,9,414*16)]:
        out = folder/("bench-"+label)
        program = folder/(label+".ir.json")
        run(sys.executable, "-B", ROOT/"tools/bench.py", "--studio", player, "--program", program,
            "--out", out, "--pair", "single", "--profile", "--size", "768x432", "--frames", 11,
            "--warmup", 1, "--repeat", 1, "--fps", 90, "--rate", 120,
            *(["--fluid"] if label=="water" else []))
        data = json.loads((out/"results.json").read_bytes())["runs"][0]
        sample = data["presentation"]
        require((data["deviceSteps"], sample["pairs"], sample["outputBytes"]) == (steps,count,count*width)
                and not data["readback"] and "user_compute_ms" in data["timings"],
                label+" incorrect sampling or dispatch accounting")
        try:
            stats(folder/(label+".csv"), 1, 90, 120, **sampling_policy(json.loads(program.read_bytes())))
        except ValueError as err:
            require("Unexpected display image readback" in str(err), str(err))
        else:
            raise AssertionError(label+" benchmark admitted a captured frame")
    require(not sampling_policy(off, True)["interpolate"] and sampling_policy(legacy, True)["interpolate"],
            "Authored override lost")
    read = {"publication":{"source":"physics.rigid.previousOrCurrent"}}
    require(sampling_policy({"compute":{"steps":[{"ports":[read]}]}})["history"],
            "Generic publication missed previous sample")

    def bad(label, mutate, reason):
        doc = copy.deepcopy(preset)
        mutate(doc, doc["presentation"]["transform"])
        play("reject_"+label, doc, frames=1, reject=reason)
    bad("version", lambda d,k:d.pop("contract"), "Missing presentation contract")
    bad("capability", lambda d,k:d["contract"].pop("presentation"), "presentation")
    bad("startup", lambda d,k:d["contract"].update(startup=1), "startup contract mismatch")
    bad("digest", lambda d,k:k.update(module="Q"*64), "Invalid module digest")
    bad("entry", lambda d,k:k.update(entry="other"), "Compute entry mismatch")
    bad("width", lambda d,k:k.update(threads=7), "Workgroup size mismatch")
    bad("words", lambda d,k:k.update(params=[1]), "Push constant word count")
    bad("missing", lambda d,k:k["streams"].pop(), "binding count mismatch")
    bad("duplicate", lambda d,k:k["streams"][1].update(source=k["streams"][0]["source"]), "Duplicate temporal stream")
    bad("label", lambda d,k:k["streams"][0].update(name="wrong"), "Shader binding name")
    bad("format", lambda d,k:k["streams"][0].update(format="other.v1"), "Unresolved temporal publication")
    bad("header", lambda d,k:k["streams"][0].update(headerRecords=1), "temporal header")
    bad("foreign", lambda d,k:k["streams"][0].update(source="external.test"), "Unresolved temporal publication")
    print("Verified selected, raw and derived inputs, analytic gravity, stereo, bypass, cold history and 13 rejections")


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
        with tempfile.TemporaryDirectory(prefix="temporal-") as tmp:
            exercise(args.player.resolve(), args.node, Path(tmp))
