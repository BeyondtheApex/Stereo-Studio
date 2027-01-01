"""Drive one live Renderer process through failed and successful program and binding saves."""
import copy
import csv
import json
import re
import struct
import subprocess
import threading


def publish(path, content):
    part = path.with_suffix(".writing")
    part.write_bytes(content if isinstance(content, bytes) else json.dumps(content).encode("utf8"))
    part.replace(path)


def live(args, root, project, spec, report):
    graph = json.loads((project/"Mixed.ir.json").read_bytes())
    for entry in graph["pipelines"][0]["graph"]["outputs"]:
        entry["readback"] = entry["name"] == "instances"
    config = copy.deepcopy(spec)
    config["runtime"]["program"] = "live.world.json"
    world = (project/"World.ir.json").read_bytes()
    program, binds, runtime = [project/f"live.{k}.json" for k in ("ir", "bindings", "world")]
    publish(program, graph)
    publish(binds, config)
    publish(runtime, world)
    invalid_actor = copy.deepcopy(config)
    invalid_actor["casts"][0]["actors"][0]["skeleton"]["asset"] = "unknown.glb"
    new_color = struct.pack("<4f", .125, .5, .75, 1)
    config["runtime"]["edits"][-1]["words"] = list(struct.unpack("<4I", new_color))
    wrong = json.loads(world)
    wrong["columns"][0]["layout"] += "-incompatible"
    runtime = project/"new.world.json"
    config["runtime"]["program"] = runtime.name
    module = next(arg["module"] for step in graph["pipelines"][0]["graph"]["steps"]
                  for arg in step.values() if isinstance(arg, dict) and "module" in arg)
    spv = project/".studio"/"renderer"/(module+".spv")
    original = spv.read_bytes()
    graph["pipelines"][0]["slots"] = 3
    # Every edit waits for a visible result of the previous one. There is no
    # dependency on the speed of the CPU, a file timestamp granularity or an
    # arbitrary sleep between two writes.
    changes = [(binds, invalid_actor, "rejected", None), (binds, config, "rejected", None),
               (runtime, world, "installed", 2),
               (runtime, wrong, "rejected", None), (runtime, world, "installed", 3),
               (spv, b"damaged", "rejected", None), (spv, original, "installed", 3),
               (program, b"{", "rejected", None), (program, graph, "installed", 3)]
    outputs, metrics = root/"live-outputs", root/"live.csv"
    frames = 3200
    command = [args.player, "--headless", "--program", program, "--bindings", binds, "--validate", "--watch",
               "--profile", "--time", ".125", "--fps", "120", "--frames", str(frames),
               "--metrics", metrics, "--readback", outputs]
    receipts, counters, rows = exchange(root, command, changes, metrics, frames, 15)
    assert int(rows[receipts[-1]["frame"]]["pipeline_hits"]) > 0
    instances = (outputs/"instances.bin").read_bytes()
    assert instances[256+96:256+112] == new_color
    report["reload"] = dict(frames=frames, events=receipts, counters=counters)


def watched(root, command, changes, metrics, frames, audit=None, submissions=None):
    trace = []
    generation = None
    receipts = []
    with subprocess.Popen(command, cwd=root, text=True, errors="replace", stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT) as process:
        deadline = threading.Timer(90, process.kill)
        deadline.start()
        try:
            for line in process.stdout:
                trace.append(line)
                if not line.startswith("renderer_watch "):
                    continue
                fields = dict(re.findall(r"(\w+)=(\d+)", line))
                owner = int(fields["installation"])
                if generation is None:
                    assert "ready" in line, line
                else:
                    _, _, outcome, retained = changes[len(receipts)]
                    assert outcome in fields and (owner == generation) == (outcome == "rejected"), line
                    if retained is not None:
                        assert int(fields["retained_sources"]) == retained, line
                    frame = int(fields["frame"])
                    assert not receipts or receipts[-1]["frame"] < frame, receipts
                    receipts.append(dict(outcome=outcome, frame=frame, retained=retained, installation=owner))
                generation = owner
                if len(receipts) < len(changes):
                    publish(*changes[len(receipts)][:2])
            assert process.wait() == 0, "".join(trace)[-1800:]
        finally:
            deadline.cancel()
            if process.poll() is None:
                process.kill()
    assert len(receipts) == len(changes), "".join(trace)[-1800:]
    log = "".join(trace)
    if audit is not None:
        audit.write_text(log, encoding="utf8")
    if "--validate" in command:
        assert "Vulkan errors=0 warnings=0" in log, log[-1200:]
    else:
        assert "validation=0" in log, log[-1200:]
    counters, = [dict(field.split("=", 1) for field in ln.split()[1:]) for ln in trace if ln.startswith("renderer_inputs ")]
    assert int(counters["samples"]) == frames, counters
    rows = list(csv.DictReader(metrics.read_text(encoding="utf8").splitlines()))
    assert len(rows) == frames
    for n, row in enumerate(rows):
        count = submissions(receipts, n) if submissions else 1
        assert int(row["frame"]) == n and int(row["submissions"]) == count, row
        assert float(row["gpu_ms"]) > 0, row
        assert not n or int(row["pipeline_builds"]) == 0, row
    return receipts, counters, rows


def exchange(root, command, changes, metrics, frames, initial_tick):
    receipts, counters, rows = watched(root, command, changes, metrics, frames)
    for key in ("actor_samples", "pose_bindings"):
        assert int(counters[key]) == frames, (key, counters)
    assert int(counters["runtime_ticks"]) == int(counters["solver_ticks"]) == frames+initial_tick-1, counters
    for row in rows:
        assert int(row["draws"]) == 9 and int(row["dispatches"]) == 2, row
    return receipts, counters, rows
