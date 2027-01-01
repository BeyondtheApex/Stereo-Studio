"""Load, seek and hot-replace actual skinned casts in the public Renderer player."""
import argparse
from collections import Counter
import csv
import json
from pathlib import Path
import shutil
import struct
from tempfile import TemporaryDirectory

from player import engine, here, run, save, snapshot
from reload import publish, watched


def bake(args, project, size):
    imported = run(args.inspect, "--ts", *[project/"studio.glb"]*size, cwd=project)
    layout = json.loads(imported.split("export const layout=", 1)[1].rsplit(" as const", 1)[0])
    assert len(layout["actors"]) == size and len(layout["materials"]) == 1
    filename = "Studio.ts" if size == 2 else "Studio16.ts"
    assert (here/filename).read_text(encoding="utf8") == imported, "Stale actor layout, rerun run.py --write-layout"
    entry = "Pair" if size == 2 else "Ensemble"
    tool = [args.node, engine/"authoring/build.mjs"]
    run(*tool, "--renderer", here/(entry+".ts"), "--shaders", here/"shaders.json",
        "--out", project/f"{size}.ir.json", cwd=project)
    run(*tool, "--bindings", here/(entry+"Bindings.ts"),
        "--out", project/f"{size}.bindings.json", cwd=project)
    return layout


def render(args, project, layout, name, time):
    size = len(layout["actors"])
    output = project/name
    metrics = project/(name+".csv")
    frames = 2
    log = run(args.player, "--program", project/f"{size}.ir.json",
              "--bindings", project/f"{size}.bindings.json", "--headless", "--validate", "--profile",
              "--time", str(time), "--fps", "120", "--frames", str(frames),
              "--readback", output, "--metrics", metrics, cwd=project)
    assert "Vulkan errors=0 warnings=0" in log and "physics steps=" not in log, log
    data = snapshot(output)
    assert set(data) == {"id.bin", "color.bin"} | {f"pose{i}.bin" for i in range(size)}
    assert len(set(data.values())) == len(data)
    for i in range(size):
        block = (output/f"pose{i}.bin").read_bytes()
        assert len(block) == 16*64 and all(v == v and abs(v) < 1e8 for (v,) in struct.iter_unpack("<f", block))
    ids = (output/"id.bin").read_bytes()
    pixels = 320*480
    assert len(ids) == pixels*8 and ids[:pixels*4] != ids[pixels*4:]
    assert (output/"color.bin").stat().st_size == pixels*16
    eyes = []
    for eye in range(2):
        counts = Counter(n for (n,) in struct.iter_unpack("<I", ids[eye*pixels*4:(eye+1)*pixels*4]))
        assert set(counts) == set(range(size+1)) and min(counts.values()) > 100, counts
        eyes.append(dict(counts))
    line, = [line for line in log.splitlines() if line.startswith("renderer_inputs ")]
    counters = {k:int(v) for k,v in (p.split("=", 1) for p in line.split()[1:]) if k != "sample_ms"}
    fields = layout["bytes"]
    assert counters["geometry_bytes"] == sum(fields[k] for k in (
        "rest", "indices", "shapeRows", "shapeDeltas", "correctedSkin", "batches")), counters
    assert counters["map_bytes"] == 2048*2048*4 and counters["actor_samples"] == frames, counters
    assert counters["palette_bytes"] == fields["jointWorld"]*frames, counters
    assert counters["morph_bytes"] > 0 and not counters["solver_ticks"] and not counters["runtime_ticks"], counters
    rows = list(csv.DictReader(metrics.read_text(encoding="utf8").splitlines()))
    assert len(rows) == frames
    for i, row in enumerate(rows):
        assert int(row["draws"]) == size and int(row["dispatches"]) == int(row["submissions"]) == 1, row
        assert int(row["readback_bytes"]) == pixels*24+1024*size, row
        assert int(row["frame"]) == i and float(row["gpu_ms"]) > 0 and (not i or not int(row["pipeline_builds"])), row
    return dict(size=size, time=time, batches=fields["batches"], outputs=data, pixels=eyes, costs=counters)


def trial(args, project, name, frames, validate, *, hold=False):
    def load(size):
        graph = json.loads((project/f"{size}.ir.json").read_bytes())
        for output in graph["pipelines"][0]["graph"]["outputs"]:
            output["readback"] = output["name"].startswith("pose")
        return graph, (project/f"{size}.bindings.json").read_bytes()
    narrow, pair = load(2)
    wide, ensemble = load(16)
    program, document = project/"live.json", project/"cast.json"
    publish(program, narrow)
    publish(document, pair)
    changes = [(program, wide, "rejected", None), (document, ensemble, "installed", 0),
               (program, narrow, "rejected", None), (document, pair, "installed", 0)]
    out, metrics = project/name, project/(name+".csv")
    command = [args.player, "--program", program, "--bindings", document, "--headless",
               "--profile", "--watch", "--time", "1.25", "--fps", "120", "--frames", str(frames),
               "--readback", out, "--metrics", metrics]
    if validate:
        command.append("--validate")
    return watched(project, command, changes[:2] if hold else changes, metrics, frames, project/(name+".log"))


def switching(args, project, small, large, name="switch", validate=True):
    events, costs, rows = trial(args, project, name, 3600 if validate else 7200, validate)
    out = project/name
    return verify_switch(out, small, large, events, costs, rows, validate)


def verify_switch(out, small, large, events, costs, rows, require_reuse, *, hold=False):
    frames = len(rows)
    assert len(events) == (2 if hold else 4)
    start, stop = events[1]["frame"], frames if hold else events[-1]["frame"]
    assert 0 < start < stop and (hold or stop < frames)
    for i, row in enumerate(rows):
        size = 16 if start <= i < stop else 2
        assert int(row["draws"]) == size and int(row["dispatches"]) == 1, row
        assert int(row["readback_bytes"]) == size*1024, row
        expected = size+1 if i in (start, stop) else size-1 if i == 0 else 0
        assert int(row["pipeline_hits"]) == expected, row
    final = large if hold else small
    assert snapshot(out) == {k:v for k,v in final["outputs"].items() if k.startswith("pose")}
    mesh = small["costs"]["geometry_bytes"]-small["batches"]
    if require_reuse or "cast_replacements" in costs:
        changes = len(events)//2
        assert int(costs["cast_replacements"]) == changes and int(costs["cast_samples"]) == frames, costs
        assert int(costs["cast_changed_geometry"]) == large["batches"]+(0 if hold else small["batches"]), costs
        assert int(costs["cast_retained_geometry"]) == changes*mesh and int(costs["cast_changed_maps"]) == 0, costs
        assert int(costs["cast_retained_maps"]) == changes*small["costs"]["map_bytes"], costs
        assert int(costs["actor_samples"]) == frames-events[-1]["frame"]
    return dict(events=events, frames=frames, costs=costs, compact=frames-stop+start, extended=stop-start)


def edited_assets(args, project, layout, compact):
    # Equal-size edits of a disposable GLB. Preserve every name, role, shape,
    # animation track and resource size. Only the selected bytes can tell the
    # old publication from the new one.
    path = project/"studio.glb"
    original = path.read_bytes()
    length, = struct.unpack_from("<I", original, 12)
    model = json.loads(original[20:20+length])
    assert model["images"][1]["name"] == "rig_basecolor"
    i = original.index(b'"bufferView":1', original.index(b'"rig_basecolor"'))
    image = original[:i]+original[i:].replace(b'"bufferView":1', b'"bufferView":0', 1)
    position = model["meshes"][0]["primitives"][0]["attributes"]["POSITION"]
    accessor = model["accessors"][position]
    assert accessor["componentType"] == 5126 and accessor["type"] == "VEC3"
    vertex = 28+length+model["bufferViews"][accessor["bufferView"]]["byteOffset"]+accessor["byteOffset"]
    mesh = bytearray(original)
    struct.pack_into("<f", mesh, vertex, struct.unpack_from("<f", mesh, vertex)[0]+.015)
    assert len(mesh) == len(image) == len(original)
    results = {}
    for key, data in (("map", image), ("mesh", bytes(mesh))):
        publish(path, original)
        out, metrics = project/("edit-"+key), project/("edit-"+key+".csv")
        frames = 1800
        command = [args.player, "--program", project/"2.ir.json", "--bindings", project/"2.bindings.json",
                   "--headless", "--validate", "--watch", "--profile", "--time", "1.25", "--fps", "120",
                   "--frames", str(frames), "--metrics", metrics, "--readback", out]
        events, costs, rows = watched(project, command, [(path, data, "installed", 0)], metrics, frames)
        assert not any(int(row["pipeline_hits"]) for row in rows[1:])
        assert int(costs["cast_samples"]) == frames and int(costs["cast_replacements"]) == 1
        expected = render(args, project, layout, "check-"+key, 1.25)
        assert expected["outputs"] == snapshot(out)
        if key == "map":
            assert expected["outputs"]["color.bin"] != compact["outputs"]["color.bin"]
            for name, digest in compact["outputs"].items():
                assert name == "color.bin" or digest == expected["outputs"][name]
            assert int(costs["map_bytes"]) == compact["costs"]["map_bytes"] and int(costs["geometry_bytes"]) == 0
        else:
            for n in (0, 1):
                assert expected["outputs"][f"pose{n}.bin"] != compact["outputs"][f"pose{n}.bin"]
            assert int(costs["geometry_bytes"]) >= layout["bytes"]["rest"] and int(costs["map_bytes"]) == 0
            assert int(costs["cast_retained_geometry"]) >= layout["bytes"]["indices"]
        for source, before in (("geometry", "geometry_bytes"), ("maps", "map_bytes")):
            assert int(costs["cast_changed_"+source])+int(costs["cast_retained_"+source]) == compact["costs"][before]
        results[key] = dict(events=events, costs=costs, outputs=expected["outputs"])
    return results


def execute(args, project):
    for file in ("studio.glb", "studio.face.json"):
        shutil.copyfile(engine/"assets/characters"/file, project/file)
    pair, ensemble = [bake(args, project, n) for n in (2, 16)]
    for key in pair["bytes"]:
        multiplier = 8 if key in ("jointWorld", "shapeWeights", "batches") else 1
        assert pair["bytes"][key]*multiplier == ensemble["bytes"][key], key
    compact = render(args, project, pair, "compact", 1.25)
    extended = render(args, project, ensemble, "extended", 1.25)
    earlier = render(args, project, ensemble, "earlier", .125)
    replay = render(args, project, ensemble, "replay", 1.25)
    assert extended == replay
    for i in range(16):
        key = f"pose{i}.bin"
        assert extended["outputs"][key] != earlier["outputs"][key]
        if i < 2:
            assert extended["outputs"][key] == compact["outputs"][key]
    assert compact["costs"]["morph_bytes"]*8 == extended["costs"]["morph_bytes"]
    live = switching(args, project, compact, extended)
    edits = edited_assets(args, project, pair, compact)
    return dict(compact=compact, extended=extended, seek=earlier, replay=True, live=live, edits=edits)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--node", required=True)
    for key in ("inspect", "player", "out"):
        parser.add_argument("--"+key, type=Path, required=True)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=args.out) as folder:
        result = execute(args, Path(folder))
        save(args.out/"report.json", result)
    print(json.dumps(result["live"]))


if __name__ == "__main__":
    main()
