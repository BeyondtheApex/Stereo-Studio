"""A device graph and a native table feed the exact same actor graph."""
import argparse
import copy
import csv
import json
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory

from player import checked, digest, engine, here, run, save, snapshot, words
from reload import publish, watched


def bake(args, project):
    tool = [args.node, engine/"authoring/build.mjs"]
    for name in ("Mixed", "DeviceInputs", "DeviceStart"):
        manifest = "shaders.json" if name == "Mixed" else "device.json"
        run(*tool, "--renderer", here/(name+".ts"), "--shaders", here/manifest, "--out",
            project/(name+".ir.json"), cwd=project)
    run(*tool, "--bindings", here/"DeviceBindings.ts", "--out", project/"device.bindings.json", cwd=project)
    for file in ("studio.glb", "studio.face.json"):
        shutil.copyfile(engine/"assets/characters"/file, project/file)


def recording(spec, changed):
    coords = (-.4, 1.18, .23) if changed else (0, 0, 0)
    accent = (.2, .1, 1, 1) if changed else (0, 0, 1, 1)
    rows = words(*([1]*8), *accent)
    pose = words(0, 0, 0, 1, *coords)+[0]*21
    return dict(spec, tables=[dict(unit="actors", port=key, stride=stride, samples=[dict(t=0, words=data)])
                              for key, stride, data in (("poses", 4, pose), ("tint", 16, rows))])


def render(args, project, graph, bindings, name, device, external=None):
    frames = 4
    output, metrics = project/name, project/(name+".csv")
    host = [args.external, external, bindings] if external else [args.player, "--bindings", bindings]
    log = run(*host, "--program", graph, "--headless", "--profile", "--validate",
              "--time", ".0125", "--fps", "90", "--frames", str(frames), "--readback", output,
              "--metrics", metrics, cwd=project)
    assert "Vulkan errors=0 warnings=0" in log and "physics steps=" not in log, log
    line, = [line for line in log.splitlines() if line.startswith("renderer_inputs ")]
    costs = {k:int(v) for k,v in (p.split("=", 1) for p in line.split()[1:]) if k != "sample_ms"}
    for key in ("runtime_ticks", "solver_ticks", "pose_bindings", "column_publications"):
        assert costs[key] == 0, costs
    assert costs["samples"] == costs["actor_samples"] == frames, costs
    recorded = not device and not external
    assert costs["recording_bytes"] == (160 if recorded else 0), costs
    assert costs["recording_publications"] == (2 if recorded else 0), costs
    if external:
        assert costs["external_samples"] == frames, costs
        if external == "device":
            assert costs["external_busy"] == 1 and costs["external_bytes"] == 64, costs
            assert costs["external_dispatches"] == costs["external_submissions"] == frames, costs
            assert not costs["external_reads"] and not costs["external_copies"] and costs["external_peak"], costs
        else:
            assert costs["external_publications"] == 2 and costs["external_bytes"] == 160, costs
            assert not costs["external_busy"] and costs["external_hits"] == 2*(frames-1), costs
    rows = list(csv.DictReader(metrics.read_text(encoding="utf8").splitlines()))
    assert len(rows) == frames
    for i, row in enumerate(rows):
        assert int(row["frame"]) == i and int(row["draws"]) == 9, row
        assert int(row["submissions"]) == 1+device and int(row["dispatches"]) == 2+device, row
        assert int(row["readback_bytes"]) == 32071552 and not int(row["copy_bytes"]), row
        assert float(row["gpu_ms"]) > 0 and (not i or not int(row["pipeline_builds"])), row
        if i >= 2:
            assert int(row["allocations"]) == int(row["upload_bytes"]) == 0, row
    prefix = "actors." if device else ""
    files = snapshot(output)
    assert len(files) == 7 and all(k.startswith(prefix) for k in files)
    return dict(costs=costs, outputs={k.removeprefix(prefix):v for k,v in files.items()})


def reconnect(args, project, spec, original):
    def compact(name):
        document = json.loads((project/(name+".ir.json")).read_bytes())
        for output in document["pipelines"][-1]["graph"]["outputs"]:
            output["readback"] = output["name"] == "instances"
        return document

    program, bindings = project/"active.ir.json", project/"active.bindings.json"
    device, altered, native = map(compact, ("DeviceStart", "DeviceInputs", "Mixed"))
    publish(program, device)
    publish(bindings, spec)
    wrong = copy.deepcopy(device)
    wrong["pipelines"][-1]["links"][0]["output"] = "transforms"
    lost = copy.deepcopy(device)
    lost["pipelines"].pop(0)
    changes = [
        (program, wrong, "rejected", None),
        (program, altered, "installed", 1),
        (program, native, "rejected", None),
        (bindings, recording(spec, True), "installed", 1),
        (program, device, "rejected", None),
        (bindings, spec, "installed", 1),
        (program, lost, "rejected", None),
    ]
    out, metrics = project/"watched", project/"watched.csv"
    frames = 6400
    command = [args.player, "--program", program, "--bindings", bindings, "--headless", "--profile",
               "--validate", "--watch", "--time", "1.25", "--fps", "120", "--frames", str(frames),
               "--readback", out, "--metrics", metrics]

    def submissions(events, i):
        return 1 if events[3]["frame"] <= i < events[5]["frame"] else 2

    events, counts, rows = watched(project, command, changes, metrics, frames, project/"watch.log", submissions)
    assert int(counts["actor_samples"]) == frames, counts
    assert not any(int(counts[k]) for k in ("runtime_ticks", "solver_ticks", "recording_publications")), counts
    for i, row in enumerate(rows):
        assert int(row["draws"]) == 9 and int(row["dispatches"]) == 1+submissions(events, i), row
        assert int(row["readback_bytes"]) == 384 and not int(row["copy_bytes"]), row
    # A dangling producer was the last attempted save. The original set of
    # device controls must still be the one visible to the consumer.
    assert snapshot(out) == {"actors.instances.bin": original["instances.bin"]}
    return dict(events=events, frames=frames, costs=counts,
                native_frames=events[5]["frame"]-events[3]["frame"])


def physical(args, project, direct, expected):
    # Same endpoint of the recording, now driven by a fixed-step solver
    # and ECS row edits. Optional so a build without an SDK tests both of
    # the other publishers on its own.
    tool = [args.node, engine/"authoring/build.mjs"]
    path = project/"live.bindings.json"
    run(*tool, "--runtime", here/"World.ts", "--out", project/"World.ir.json", cwd=project)
    run(*tool, "--bindings", here/"Bindings.ts", "--out", path, cwd=project)
    out, metrics = project/"physical", project/"physical.csv"
    log = run(args.player, "--program", direct, "--bindings", path, "--headless", "--profile", "--validate",
              "--time", ".0125", "--fps", "90", "--frames", "4", "--readback", out,
              "--metrics", metrics, cwd=project)
    checked(log, metrics, 4, 1, 9, 32071552)
    assert snapshot(out) == expected
    line, = [line for line in log.splitlines() if line.startswith("renderer_inputs ")]
    costs = {k:int(v) for k,v in (p.split("=", 1) for p in line.split()[1:]) if k != "sample_ms"}
    assert costs["actor_samples"] == costs["pose_bindings"] == 4, costs
    assert costs["runtime_ticks"] == costs["solver_ticks"] == 5 and costs["column_publications"] == 2, costs
    assert costs["solver_bridge_upload"] == costs["recording_publications"] == 0, costs
    return costs


def execute(args, project):
    bake(args, project)
    path = project/"device.bindings.json"
    spec = json.loads(path.read_bytes())
    direct = project/"Mixed.ir.json"
    target = json.loads(direct.read_bytes())["pipelines"][0]["graph"]
    run(args.external, "missing", "DeviceInputs", "--program", direct, "--headless", "--frames", "1",
        cwd=project, reject="Missing Renderer input actors/poses")
    cases = []
    for i, name in enumerate(("DeviceStart", "DeviceInputs")):
        staged = project/(name+".ir.json")
        graph = json.loads(staged.read_bytes())["pipelines"][-1]["graph"]
        assert graph == target
        recorded = save(project/(name+".bindings.json"), recording(spec, i))
        gpu = render(args, project, staged, path, name+"-gpu", True)
        native = render(args, project, direct, recorded, name+"-native", False)
        assert gpu["outputs"] == native["outputs"]
        external = {}
        for mode in ("mapped", "device"):
            result = render(args, project, direct, name, name+"-external-"+mode, False, mode)
            assert result["outputs"] == native["outputs"]
            external[mode] = result["costs"]
        for costs in [gpu["costs"], *external.values()]:
            for key in ("map_bytes", "geometry_bytes", "palette_bytes", "morph_bytes", "uniform_bytes"):
                assert costs[key] == native["costs"][key], key
        cases.append(dict(device=gpu, native=native["costs"], external=external))
    initial, final = [case["device"]["outputs"] for case in cases]
    assert initial["vertices.bin"] == final["vertices.bin"]
    for field in ("instances.bin", "color.bin", "id.bin", "shadow.bin"):
        assert initial[field] != final[field], field
    solver = physical(args, project, direct, final) if args.physical else None
    live = reconnect(args, project, spec, initial)
    return dict(consumer=digest(direct.read_bytes()), cases=cases, live=live, physical=solver)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--node", required=True)
    parser.add_argument("--player", type=Path, required=True)
    parser.add_argument("--external", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--physical", action="store_true")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=args.out) as folder:
        report = execute(args, Path(folder))
        save(args.out/"report.json", report)
        print(json.dumps(report["live"]))


if __name__ == "__main__":
    main()
