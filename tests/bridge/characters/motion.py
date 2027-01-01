"""Drive the production skin kernel through four independently owned motion paths."""
import argparse
import copy
import csv
import json
from pathlib import Path
import shutil
import struct
from tempfile import TemporaryDirectory

from device_inputs import recording
from player import engine, here, run, save, snapshot
from reload import publish, watched

matrix = "cast.jointWorld"
weights = "cast.shapeWeights"


def bake(args, root):
    tool = [args.node, engine/"authoring/build.mjs"]
    for stem in ("Mixed", "Motion", "MotionLinked"):
        run(*tool, "--renderer", here/(stem+".ts"), "--shaders", here/"motion.json",
            "--out", root/(stem+".ir.json"), cwd=root)
    run(*tool, "--runtime", here/"MotionWorld.ts", "--out", root/"MotionWorld.ir.json", cwd=root)
    run(*tool, "--bindings", here/"MotionBindings.ts", "--out", root/"motion.bindings.json", cwd=root)
    for file in ("studio.glb", "studio.face.json"):
        shutil.copyfile(engine/"assets/characters"/file, root/file)


def read(file):
    return json.loads(file.read_bytes())


def run_case(args, root, name, program, spec, delegated, ecs=False):
    destination = root/name
    metrics = root/(name+".csv")
    log = run(args.player, "--headless", "--profile", "--validate", "--fps", "90", "--time", ".05",
              "--frames", "4", "--metrics", metrics, "--readback", destination,
              "--bindings", save(root/(name+".bindings.json"), spec),
              "--program", root/(program+".ir.json"), cwd=root)
    assert "Vulkan errors=0 warnings=0" in log, log
    line, = [ln for ln in log.splitlines() if ln.startswith("renderer_inputs ")]
    counts = {k: int(v) for k, v in (p.split("=") for p in line.split()[1:]) if k != "sample_ms"}
    assert counts["samples"] == counts["actor_samples"] == 4, counts
    assert not counts["solver_ticks"] and not counts["solver_bridge_upload"]
    assert (not counts["palette_bytes"]) == (matrix in delegated), counts
    assert (not counts["morph_bytes"]) == (weights in delegated), counts
    assert bool(counts["runtime_ticks"]) == ecs
    loaded = sum(4*len(t["samples"][0]["words"]) for t in spec["tables"])
    assert counts["recording_bytes"] == loaded and counts["recording_publications"] == len(spec["tables"])
    rows = list(csv.DictReader(metrics.read_text(encoding="utf8").splitlines()))
    assert len(rows) == 4
    for i, row in enumerate(rows):
        assert i == int(row["frame"]) and int(row["draws"]) == 9
        assert int(row["submissions"]) == 1+(program == "MotionLinked")
        assert int(row["dispatches"]) == 2+(program != "Mixed")
        assert int(row["readback_bytes"]) == 32071552 and not int(row["copy_bytes"])
        assert float(row["gpu_ms"]) > 0 and (not i or not int(row["pipeline_builds"]))
        assert i < 2 or not (int(row["allocations"]) or int(row["upload_bytes"]))
    results = {k.removeprefix("actors."): v for k, v in snapshot(destination).items()}
    assert len(results) == 7
    ids, = destination.glob("*id.bin")
    assert {101, 102, 103} <= {i for i, in struct.iter_unpack("<I", ids.read_bytes())}
    return dict(counts=counts, results=results)


def bad_dispatch(ir, kind):
    broken = copy.deepcopy(ir)
    graph = broken["pipelines"][-1]["graph"]
    step, = [s for s in graph["steps"] if s["name"] == "cast.skin"]
    arg, = [v["view"] for v in step["kernel"]["args"] if v["name"] == "jointWorld"]
    entry = graph["resources"][arg["index"]]
    if kind == "output":
        output, = [r for r in graph["resources"] if r["name"] == "cast.vertices"]
        output["width"] += 64
    elif kind == "alias":
        arg["index"] = len(graph["resources"])
        graph["resources"].append(dict(entry, name="standIn", external=True))
    elif kind in ("size", "offset"):
        entry["width"] += 64
        if kind == "offset":
            arg["first"] = 64
    elif kind == "groups":
        step["groups"][0] += 1
    else:
        raise ValueError(kind)
    return broken


def reject(args, root, host, recording, runtime, world):
    def check(ir, spec, error):
        run(args.player, "--headless", "--frames", "1", "--program", save(root/"bad.ir.json", ir),
            "--bindings", save(root/"bad.bindings.json", spec), cwd=root, reject=error)

    direct = read(root/"Mixed.ir.json")
    for kind in ("alias", "size", "offset", "groups"):
        error = "Incompatible character dispatch" if kind == "groups" else "Incompatible character stream "+matrix
        check(bad_dispatch(direct, kind), host, error)
    check(bad_dispatch(direct, "output"), host, "Incompatible character stream cast.vertices")
    for plan in ("Motion", "MotionLinked"):
        check(read(root/(plan+".ir.json")), recording, "Incompatible character provider")
    wrong = copy.deepcopy(recording)
    wrong["tables"][-2]["stride"] = 4
    check(direct, wrong, "Incompatible character provider")
    for change in (dict(layout="unrelated"), dict(countPort="jointCount"), dict(stride=16)):
        wrong = copy.deepcopy(runtime)
        wrong["runtime"]["columns"][0].update(change)
        check(direct, wrong, "Incompatible character provider")
    missing = copy.deepcopy(world)
    missing["columns"][1]["words"].pop()
    missing["columns"][1]["owners"].pop()
    save(root/"missing.json", missing)
    check(direct, dict(runtime, runtime=dict(runtime["runtime"], program="missing.json")), "Incomplete character column")
    edit = dict(tick=1, space="skeleton", owner="row3", column="jointWorld")
    check(direct, dict(runtime, runtime=dict(runtime["runtime"], edits=[edit])), "Cannot remove an indexed character row")


def exchange(args, root, host, recording, reference):
    def compact(name):
        ir = read(root/(name+".ir.json"))
        for output in ir["pipelines"][-1]["graph"]["outputs"]:
            output["readback"] = output["name"] == "id"
        return ir

    current = root/"active.ir.json"
    bindings = root/"active.bindings.json"
    inside, direct, linked = map(compact, ("Motion", "Mixed", "MotionLinked"))
    publish(current, inside)
    publish(bindings, host)
    lost = copy.deepcopy(linked)
    lost["pipelines"].pop(0)
    changes = [(current, bad_dispatch(inside, "alias"), "rejected", None),
               (current, direct, "installed", 2), (bindings, recording, "installed", 2),
               (current, inside, "rejected", None), (bindings, host, "installed", 3),
               (current, linked, "installed", 3), (current, lost, "rejected", None)]
    dest, metrics = root/"held", root/"held.csv"
    frames = 4800
    command = [args.player, "--headless", "--bindings", bindings, "--program", current,
               "--frames", str(frames), "--time", ".05", "--fps", "90", "--watch",
               "--profile", "--validate", "--readback", dest, "--metrics", metrics]

    def submissions(events, frame):
        return 1+(frame >= events[5]["frame"])

    events, counts, rows = watched(root, command, changes, metrics, frames, root/"watch.log", submissions)
    assert int(counts["cast_samples"]) == frames and int(counts["cast_replacements"]) == 2, counts
    assert int(counts["cast_changed_maps"]) == int(counts["cast_changed_geometry"]) == 0
    assert int(counts["cast_retained_maps"]) > 0 and int(counts["cast_retained_geometry"]) > 0
    for i, row in enumerate(rows):
        host_motion = events[1]["frame"] <= i < events[4]["frame"]
        assert int(row["draws"]) == 9 and int(row["dispatches"]) == 3-host_motion
        assert int(row["readback_bytes"]) == 768000 and not int(row["copy_bytes"])
    assert snapshot(dest) == {"actors.id.bin": reference["id.bin"]}
    return dict(events=events, frames=frames, counts=counts)


def exercise(args, root):
    spec = read(root/"motion.bindings.json")
    world = read(root/"MotionWorld.ir.json")
    host = recording({k:v for k,v in spec.items() if k != "runtime"}, True)
    whole = {matrix, weights}
    tables = [dict(unit="actors", port="cast."+col["name"], stride=col["stride"],
                   samples=[dict(t=0, words=col["words"])]) for col in world["columns"]]
    native = dict(host, tables=host["tables"]+tables)
    ecs = dict(host, runtime=spec["runtime"])
    reject(args, root, host, native, ecs, world)
    cases = {}
    for key, graph, source in (("recorded", "Mixed", native), ("ecs", "Mixed", ecs),
                               ("local", "Motion", host), ("linked", "MotionLinked", host)):
        cases[key] = run_case(args, root, key, graph, source, whole, key == "ecs")
    reference = cases["recorded"]["results"]
    assert all(c["results"] == reference for c in cases.values())
    assert cases["ecs"]["counts"]["column_bytes"] == cases["recorded"]["counts"]["recording_bytes"]-160
    assert read(root/"Mixed.ir.json")["pipelines"][0]["graph"] == read(root/"MotionLinked.ir.json")["pipelines"][-1]["graph"]
    for table, column in zip(tables, spec["runtime"]["columns"], strict=True):
        name = column["column"]
        held = dict(host, tables=host["tables"]+[table])
        partial = dict(host, runtime=dict(spec["runtime"], columns=[column]))
        record = run_case(args, root, name, "Mixed", held, {column["port"]})
        from_ecs = run_case(args, root, name+"-ecs", "Mixed", partial, {column["port"]}, True)
        assert record["results"] == from_ecs["results"]
        assert record["results"]["vertices.bin"] != reference["vertices.bin"]
        cases[name], cases[name+"-ecs"] = record, from_ecs
    return dict(cases=cases, changes=exchange(args, root, host, native, reference))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--player", type=Path, required=True)
    parser.add_argument("--node", required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=args.out) as folder:
        project = Path(folder)
        bake(args, project)
        report = exercise(args, project)
        save(args.out/"report.json", report)
        shutil.copyfile(project/"watch.log", args.out/"watch.log")
        print(json.dumps(report["changes"]))


if __name__ == "__main__":
    main()
