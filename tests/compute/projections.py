"""Current scene projections pass through the same graph as physics and drawing."""
import argparse
import copy
import csv
import json
import os
from pathlib import Path
import re
import shutil
import tempfile

from output_edits import watch
from playback import ROOT, TESTS, require, run


def publish(node, directory, script, name, outputs, views, count):
    settings = directory / (name + ".settings.json")
    settings.write_text(json.dumps(dict(rows=count, capacity=count, sample="presented",
                                        outputs=outputs, views=views)), encoding="utf8")
    args = ["--asset", "settings=" + str(settings)]
    if script == "physical_visibility":
        limit = directory / (name + ".limit.txt")
        limit.write_text(str(count), encoding="utf8")
        args += ["--asset", "visibleCapacity=" + str(limit)]
    dest = directory / (name + ".ir.json")
    run(node, ROOT / "authoring/build.mjs", TESTS / (script + ".ts"), "--out", dest, *args)
    return dest


def timing_inputs(cases, node, directory):
    from physical_cost import COUNTS, VISIBILITY, programs
    outputs = json.loads((cases / "native.ir.json").read_bytes())["outputs"]
    for n in COUNTS:
        path = publish(node, directory, "physical_visibility", f"compact_{n}_{n}", outputs,
                       [["head", "left"], ["head", "right"]], n)
        doc = json.loads(path.read_bytes())
        doc["compute"]["steps"][-1]["params"][1] = 1
        (directory / f"padded_{n}_{n}.ir.json").write_text(json.dumps(doc), encoding="utf8")
        programs(directory, n, VISIBILITY)


def exercise(player, native, cases, node, directory):
    def load(name):
        return json.loads((cases / (name + ".ir.json")).read_bytes())["outputs"]

    outputs = load("extra")
    views = [["head", "left"], ["head", "right"], ["tripod", "center"]]
    current = publish(node, directory, "physical_visibility", "projected", outputs, views, 65)
    compact = json.loads(current.read_bytes())
    full = json.loads(publish(node, directory, "physical", "direct", outputs, views, 65).read_bytes())
    probe = run(native, current)
    (directory / "raw.log").write_text(probe, encoding="utf8")
    require("projection_checks=6 tested_spheres=65 logical_views=3" in probe, probe)

    def play(label, spec, count=1, reject=None):
        path = directory / (label + ".ir.json")
        path.write_text(json.dumps(spec), encoding="utf8")
        table = directory / (label + ".csv")
        shot = directory / (label + ".png")
        output = run(player, "--program", path, "--headless", "--no-capture", "--validate",
                     "--size", "768x432", "--fps", "90", "--rate", "120", "--shadow", "256",
                     "--frames", count, "--metrics", table, "--shot", shot, reject=reject,
                     env={**os.environ, "STUDIO_GPU_TRACE": "1"})
        (directory / (label + ".log")).write_text(output, encoding="utf8")
        if reject:
            require(not shot.exists(), "Rejected view submitted an image")
            return
        require("Vulkan errors=0 warnings=0" in output, output)
        frames = list(csv.DictReader(table.read_text(encoding="utf-8-sig").splitlines()))
        require(len(frames)==count and all(f["presented"]=="1" for f in frames), output)
        require(output.count("submissions=1 draws=")==count, "Unexpected submit count")
        if "compute" in spec:
            activity = re.findall(r"gpu_geometry frame=(\d+) uploads=(\d+) peak_bytes=(\d+) readback_bytes=(\d+)", output)
            require(len(activity)==count and all(f==str(i) and up==read=="0"
                    for i,(f,up,_,read) in enumerate(activity)), "Projection caused a host transfer")
        return shot.read_bytes(), (directory / (label+"-right.png")).read_bytes(), frames

    for frames in (1, 7):
        a = play("compact"+str(frames), compact, frames)
        b = play("full"+str(frames), full, frames)
        require(a[:2]==b[:2], "View-based compaction changed one or both eyes")
        def work(samples):
            return [[row[k] for k in ("version", "tick", "render_upload_bytes", "render_readback_bytes")]
                    for row in samples]
        require(work(a[2])==work(b[2]), "Changed clock or renderer transfer work")
    empty = copy.deepcopy(compact)
    empty.pop("compute")
    blank = play("empty", empty, 7)
    require(all(p!=q for p,q in zip(a[:2],blank[:2])), "Invisible mesh comparison")

    # Keep the display pair unchanged. Move only the camera selected as
    # the sole culling source. All triangles move behind its near plane.
    hidden = copy.deepcopy(outputs)
    hidden["pipelines"][1]["views"][0]["camera"] = dict(yaw=0, pitch=0, distance=.2, pivot=[0,1.5,0])
    path = publish(node, directory, "physical_visibility", "near", hidden, views[-1:], 65)
    clipped = play("clipped", json.loads(path.read_bytes()), 7)
    require(clipped[:2]==blank[:2], "Camera selection did not suppress off-screen primitives")
    require(a[:2]!=clipped[:2], "Selecting a different observer had no effect")

    def mutate(label, change, nativeError, sdkError=None):
        bad = copy.deepcopy(compact)
        source = next(s for s in bad["compute"]["steps"] if s["name"]=="selectViews")
        change(bad, source["ports"][0])
        play(label, bad, reject=nativeError)
        if sdkError:
            run(node, ROOT / "authoring/build.mjs", "--verify", directory/(label+".ir.json"), reject=sdkError)

    mutate("unknown", lambda _, port: port["view"].update(view="missing"),
           "Unknown scene view", "unknown scene view")
    mutate("missing", lambda _, port: port["view"].update(pipeline="missing"),
           "Unknown scene pipeline", "unknown scene view")
    mutate("write", lambda _, port: port.update(access="write"),
           "Expected one read-only view input", "invalid view port")
    mutate("retired", lambda _, port: port.update(physics=dict(channel="rigid", sample="current")),
           r"Unknown field in StoragePort at compute\.steps\[3\]\.ports\[0\]\.physics", "compute/steps/3/ports/0/physics")
    mutate("conflict", lambda _, port: port.update(publication=dict(source="physics.rigid",format="pose.transform.v1")),
           "Expected exactly one storage source", "expected a single source")
    mutate("inactive", lambda bad, _: bad.update(outputs=load("camera-only")),
           "Expected an active current display view")
    mutate("fixed", lambda bad, _: bad.update(outputs=load("camera-fixed")),
           "Expected an active current display view", "expected a current display view")
    # All changes retain the same compute program. Change the physical
    # ordering, reject a renamed source, split, then return to Multiview.
    live = directory / "live.ir.json"
    def edit(next_routes):
        doc = dict(compact, outputs=next_routes)
        pending = live.with_suffix(".next")
        pending.write_text(json.dumps(doc), encoding="utf8")
        pending.replace(live)

    reversed_pair = copy.deepcopy(outputs)
    reversed_pair["pipelines"][0].update(grouping="strict", groups=[{"views":["right","left"]}])
    renamed = copy.deepcopy(outputs)
    renamed["pipelines"][1]["views"][0]["name"] = "changed"
    for b in renamed["bindings"]:
        if b["pipeline"]=="tripod":
            b["view"] = "changed"
    split = copy.deepcopy(outputs)
    split["pipelines"][0]["grouping"] = "disabled"
    edits = [(reversed_pair,None), (renamed,"Unknown scene view"), (split,None),
             (load("camera-only"),"Expected an active current display view"), (outputs,None)]
    edit(outputs)
    frames=1024
    table=directory/"watch.csv"
    flags=[str(player), "--program", str(live), "--headless", "--validate", "--no-capture",
           "--size", "448x252", "--shadow", "256", "--fps", "90", "--rate", "120",
           "--frames", str(frames), "--metrics", str(table), "--workers", "4", "--parallel-frame"]
    trace, cuts, _ = watch([*flags, "--watch", "--shot", str(directory/"live.png")],
                           {**os.environ,"STUDIO_GPU_TRACE":"1"}, edit, edits, directory/"watch.log", frames)
    groups = [int(v) for v in re.findall(r"gpu_outputs frame=\d+ pipelines=2 views=3 batches=(\d+) submissions=1", trace)]
    work = re.findall(r"gpu_geometry frame=\d+ uploads=(\d+) peak_bytes=(\d+) readback_bytes=(\d+)", trace)
    require(len(groups)==len(work)==frames and len(cuts)==3, "Missed activated camera plan")
    require(len(set(work))==1 and work[0][0]==work[0][2]=="0", "Unplanned compute transfer or growth")
    rows=list(csv.DictReader(table.read_text(encoding="utf-8-sig").splitlines()))
    require(len(rows)==frames, "Incomplete watch metrics")
    for i, row in enumerate(rows):
        require(groups[i]==(3 if cuts[1]<=i<cuts[2] else 2), "Split camera not applied on expected frame")
        require(int(row["version"])==((1<<40)|i) and int(row["tick"])==i*120//90, "World restarted")
    run(*flags, "--shot", directory/"stable.png")
    for eye in ("", "-right"):
        require((directory/("live"+eye+".png")).read_bytes()==(directory/("stable"+eye+".png")).read_bytes(),
                "Changed projection survived hot reconfiguration")
    print("Current view inputs passed shader, camera, graph and player checks")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--player", type=Path)
    parser.add_argument("--native", type=Path)
    parser.add_argument("--cases", type=Path, required=True)
    parser.add_argument("--node", default=shutil.which("node"))
    parser.add_argument("--output", type=Path)
    parser.add_argument("--timing-inputs", action="store_true", help="Publish matched inputs for physical_cost.py")
    args = parser.parse_args()
    if args.timing_inputs:
        if not args.output:
            parser.error("--output is required with --timing-inputs")
        args.output.mkdir(parents=True, exist_ok=False)
        timing_inputs(args.cases.resolve(), args.node, args.output.resolve())
        raise SystemExit
    if not args.player or not args.native:
        parser.error("--player and --native are required for validation")
    def run_at(folder):
        exercise(args.player.resolve(), args.native.resolve(), args.cases.resolve(), args.node, folder)
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
        run_at(args.output.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="studio-projections-") as output:
            run_at(Path(output))
