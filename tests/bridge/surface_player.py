"""One fixed-step solve feeds two public Renderer pipelines and a dedicated Runtime column."""
import argparse
import copy
import csv
import hashlib
import json
import math
import os
from pathlib import Path
import shutil
import struct
import sys
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
ENGINE = HERE.parents[1]
sys.path.insert(0, str(ENGINE / "tests/launcher"))
from graph_package import ENTRY, PHYSX, RECEIPT, check, freeze, isolated_environment, run, verify
from bundle import PROGRAM

SIZES = {"impact.forces.bin": 143, "spill.visible.bin": 414}


def save(path, data):
    path.write_text(json.dumps(data, indent=2)+"\n", encoding="utf8")
    return path


def build(args, project):
    compile_ir = [args.node, ENGINE/"authoring/build.mjs"]
    for mode, program in [("runtime", "SolverWorld"), ("renderer", "SurfacePlayer")]:
        extra = ["--shaders", HERE/"solver-surfaces.json"] if mode == "renderer" else []
        run(*compile_ir, "--"+mode, HERE/(program+".ts"), *extra,
            "--out", project/(program+".ir.json"), cwd=project)
    path = project/"dynamics.bindings.json"
    run(*compile_ir, "--bindings", HERE/"SurfaceInputs.ts", "--out", path, cwd=project)
    shutil.copy2(HERE/"DynamicsProject.ts", project/"project.ts")
    return json.loads(path.read_bytes())


def reject(args, root, project, spec):
    base = [args.player, "--headless", "--frames", "1", "--program", project/"SurfacePlayer.ir.json", "--bindings"]
    path = project/"invalid.bindings.json"
    count = 0

    def invalid(expected, change):
        nonlocal count
        bad = copy.deepcopy(spec)
        change(bad, bad["physics"])
        run(*base, save(path, bad), cwd=root, reject=expected)
        count += 1

    invalid("Wrong solver surface port", lambda _, p: p["fluid"].update(count=413))
    invalid("Wrong solver surface port", lambda _, p: p["deformable"].update(count=144))
    invalid("Inactive solver surface", lambda _, p: p["world"]["physics"].pop("fluid"))
    invalid("Unknown Renderer binding unit", lambda _, p: p["deformable"].update(unit="absent"))
    invalid("Unknown solver feedback owner", lambda _, p: p["feedback"]["rows"][0].update(owner="absent"))
    invalid("Unknown solver feedback drive", lambda _, p: p["feedback"]["rows"][0].update(body="absent"))
    invalid("Duplicate solver feedback", lambda _, p: p["feedback"]["rows"].extend(p["feedback"]["rows"]))
    invalid("Wrong solver feedback capacity", lambda _, p: p["feedback"].update(rows=p["feedback"]["rows"]*5))
    invalid("Solver feedback requires a Runtime", lambda doc, _: doc.pop("runtime"))
    invalid("Runtime requires a column", lambda _, p: p.pop("feedback"))
    reserved = dict(unit="impact", port="loads", column="solverFeedback", layout="solver-reactions-v1", stride=32)
    invalid("Reserved solverFeedback", lambda doc, _: doc["runtime"].update(columns=[reserved]))
    invalid("Edit requires a bound column", lambda doc, _: doc["runtime"].update(edits=[
        dict(tick=1, column="solverFeedback", owner="wrist", space="rig", words=[0]*8)]))
    world = json.loads((project/"SolverWorld.ir.json").read_bytes())
    column = world["columns"][0]
    for edit, reason in [({"capacity": 3}, "Column schema mismatch"),
                         ({"owners": [0], "words": [0]*8}, "Expected empty solverFeedback")]:
        save(project/"wrong.ir.json", dict(world, columns=[dict(column, **edit)]))
        invalid(reason, lambda doc, _: doc["runtime"].update(program="wrong.ir.json"))
    return count


def raw(data):
    return list(struct.unpack(f"<{len(data)//4}I", data))


def recording(unit, port, stride, data):
    return dict(unit=unit, port=port, stride=stride, samples=[dict(t=0, words=raw(data))])


def inspect(log, folder, frames, tick, *, active=True, surfaces=True, hand=False):
    check("Vulkan errors=0 warnings=0" in log and
          f"renderer frames={frames} programs=2 submissions={frames*2}" in log, log)
    metrics = list(csv.DictReader((folder/"frames.csv").read_text(encoding="utf8").splitlines()))
    check([int(m["frame"]) for m in metrics] == list(range(frames)), "Dropped renderer frame")
    expected = sum(32+16*n for n in SIZES.values())
    for i, m in enumerate(metrics):
        check(int(m["dispatches"]) == 2 and int(m["submissions"]) == 2 and int(m["draws"]) == 0 and
              int(m["readback_bytes"]) == expected and float(m["gpu_ms"]) > 0 and
              (not i or int(m["pipeline_builds"]) == 0), f"Different frame work {m}")
    data = {p.name: p.read_bytes() for p in (folder/"results").glob("*.bin")}
    check(data.keys() == SIZES.keys(), f"Wrong exported names {data.keys()}")
    for name, n in SIZES.items():
        check(len(data[name]) == 32+16*n, "Wrong array width "+name)
        values = list(struct.iter_unpack("<4f", data[name][32:]))
        check(all(math.isfinite(v) for row in values for v in row), "Invalid point "+name)
        check(len(set(values)) > n//2, "Missing surface records "+name)
    force, torque, body, observed, generation, current = struct.unpack_from("<ffIIQQ", data["impact.forces.bin"])
    target = (body == 0xffffffff and force >= 0) if hand else (body == 0 and force > 0)
    check(generation > 0 and current == tick and observed == int(tick > 0) and
          math.isfinite(torque) and math.isfinite(force) and
          (target if tick else (force == 0 and torque == 0)),
          f"Stale reaction {(force, torque, body, observed, generation, current)}")
    counters, = [dict(field.split("=", 1) for field in line.split()[1:]) for line in log.splitlines()
                 if line.startswith("renderer_inputs ")]
    costs = {key: int(counters[key]) for key in ("solver_ticks", "pose_bindings", "pose_bytes", "runtime_ticks",
             "surface_bindings", "surface_bytes", "feedback_batches", "feedback_rows", "solver_bridge_upload",
             "solver_leases", "feedback_hits", "feedback_pages", "feedback_ranges", "feedback_compared")}
    publications = min(tick+1, frames)
    changed = publications if active else 0
    counts = dict(solver_ticks=tick, pose_bindings=frames, pose_bytes=112*frames,
                  solver_leases=publications, feedback_pages=min(3, changed),
                  feedback_ranges=changed, feedback_hits=(frames-changed) if active else 0,
                  feedback_compared=max(0, changed-3)*32,
                  solver_bridge_upload=min(3, changed)*128+max(0, changed-3)*32,
                  runtime_ticks=tick if active else 0,
                  surface_bindings=2*frames if surfaces else 0,
                  surface_bytes=16*sum(SIZES.values())*frames if surfaces else 0,
                  feedback_batches=min(tick, frames) if active else 0,
                  feedback_rows=changed)
    check(all(costs[k] == n for k, n in counts.items()), f"Expected {counts}, saw {costs}")
    return data, costs


def relocated(args, root, project, reference):
    prepared, staged, cwd = root/"prepared", root/"staged", root/"empty"
    binary = args.host.resolve().parent
    run(args.node, ENGINE/"tools/launcher/launch.mjs", project/"project.ts", "--prepare",
        "--bin", binary, "--out", prepared, cwd=root)
    info = freeze(prepared/RECEIPT, staged, binary=binary, work=Path(os.environ["FRAME_WORK"]),
                  sdk=Path(os.environ["VULKAN_SDK"]))
    required = {PROGRAM, "authoring/host.bindings.json", "authoring/SolverWorld.ir.json"} | PHYSX
    check(required <= set(info["files"]), f"Missing solver files {required - set(info['files'])}")
    moved = staged.rename(root/"moved package")
    project.rename(root/"unavailable")
    prepared.rename(root/"old")
    cwd.mkdir()
    check(info == verify(moved), "Relocation broke the manifest")
    env = isolated_environment()
    if "VK_ADD_LAYER_PATH" in os.environ:
        env["VK_ADD_LAYER_PATH"] = os.environ["VK_ADD_LAYER_PATH"]
    run(moved/ENTRY, "--check", moved/RECEIPT, cwd=cwd, env=env)
    log = run(moved/ENTRY, moved/RECEIPT, cwd=cwd, env=env)
    result, costs = inspect(log, moved, 8, 3)
    check(reference == result and not list(cwd.iterdir()), "Relocated solver results changed")
    return costs


def compare(args, root):
    project = root/"input"
    project.mkdir()
    spec = build(args, project)
    report = {"rejected": reject(args, root, project, spec)}

    def render(name, seconds, frames, tick, source=None, **options):
        folder = root/name
        folder.mkdir()
        path = save(project/(name+".bindings.json"), source) if source else project/"dynamics.bindings.json"
        extra = ["--watch"] if name == "live" else []
        log = run(args.player, "--headless", "--program", project/"SurfacePlayer.ir.json", "--bindings", path,
                  "--validate", "--profile", "--fps", "240", "--time", str(seconds), "--frames", str(frames),
                  "--readback", folder/"results", "--metrics", folder/"frames.csv", *extra, cwd=folder)
        data, report[name] = inspect(log, folder, frames, tick, **options)
        return data

    cold = render("initial", 0, 1, 0)
    live = render("live", 0, 8, 3)
    for key in SIZES:
        check(cold[key][32:] != live[key][32:], "Stationary surface "+key)
    check(live == render("seek", .025, 1, 3), "Fast-forward changed the solver publication")
    hand = copy.deepcopy(spec)
    hand["physics"]["feedback"]["rows"][0]["body"] = "$hand"
    render("hand", .025, 1, 3, hand, hand=True)
    recorded = copy.deepcopy(spec)
    recorded.pop("runtime")
    physics = recorded["physics"]
    physics.pop("feedback")
    impact, spill = live["impact.forces.bin"], live["spill.visible.bin"]
    recorded["tables"] = [recording("impact", "loads", 32, impact[:32]+bytes(3*32))]
    check(live == render("no_feedback", 0, 8, 3, recorded, active=False), "Unobserved solve changed")
    physics.pop("deformable")
    physics.pop("fluid")
    recorded["tables"] += [recording("impact", "deformable", 16, impact[32:]),
                           recording("spill", "fluid", 16, spill[32:])]
    check(live == render("poses", 0, 8, 3, recorded, active=False, surfaces=False), "Pose-only solve changed")
    report["moved"] = relocated(args, root, project, live)
    report["outputs"] = {key: hashlib.sha256(value).hexdigest() for key, value in live.items()}
    save(args.out/"report.json", report)
    print(json.dumps(report))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("out", "player", "host", "node"):
        parser.add_argument("--"+option, type=Path, required=True)
    args = parser.parse_args()
    args.out = args.out.resolve()
    args.out.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=args.out) as tmp:
        compare(args, Path(tmp))
