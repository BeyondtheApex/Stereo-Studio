"""Recover the live solver and its exact ECS writer as one watched publisher."""
import argparse
import copy
import json
from pathlib import Path
import shutil
import struct
import sys
from tempfile import TemporaryDirectory

from surface_player import HERE, SIZES, build, check, recording, run, save
sys.path.insert(0, str(HERE/"characters"))
from reload import watched


def exercise(args, root):
    project = root/"project"
    project.mkdir()
    if args.fixture:
        for name in ("SolverWorld.ir.json", "SurfacePlayer.ir.json", "dynamics.bindings.json"):
            shutil.copyfile(args.fixture/name, project/name)
        shutil.copytree(args.fixture/".studio", project/".studio")
        spec = json.loads((project/"dynamics.bindings.json").read_bytes())
    else:
        spec = build(args, project)
    program, runtime, source = [project/n for n in ("SurfacePlayer.ir.json", "SolverWorld.ir.json",
                                                   "dynamics.bindings.json")]
    graph = json.loads(program.read_bytes())
    graph["pipelines"].reverse()
    world = runtime.read_bytes()
    wrong = json.loads(world)
    wrong["columns"][0]["capacity"] -= 1
    missing, hand = copy.deepcopy(spec), copy.deepcopy(spec)
    missing["physics"]["feedback"]["rows"][0]["owner"] = "gone"
    hand["physics"]["feedback"]["rows"][0]["body"] = "$hand"
    bad = copy.deepcopy(hand)
    bad["physics"]["deformable"]["count"] -= 1
    disconnected = dict(format=spec["format"], version=spec["version"], tables=[
        recording("spill", "poses", 4, bytes(112)), recording("spill", "fluid", 16, bytes(414*16)),
        recording("impact", "deformable", 16, bytes(143*16)), recording("impact", "loads", 32, bytes(128))])
    # Every replacement follows a receipt. The program reorder retains
    # one publisher with four outputs, including the new hand drive.
    changes = [(runtime, b"{", "rejected", None), (runtime, world, "installed", 1),
               (source, missing, "rejected", None), (source, hand, "installed", 0),
               (program, graph, "installed", 1), (runtime, wrong, "rejected", None),
               (runtime, world, "installed", 1), (source, bad, "rejected", None),
               (source, hand, "installed", 1), (source, disconnected, "installed", 0),
               (source, hand, "installed", 0)]
    frames, fps = 1600, 480
    metrics, audit = args.out/"reload.csv", args.out/"events.log"
    base = [args.player, "--headless", "--program", program, "--bindings", source,
            "--validate", "--profile", "--fps", str(fps)]
    command = [*base, "--watch", "--frames", str(frames), "--metrics", metrics, "--readback", root/"live"]
    events, counts, rows = watched(root, command, changes, metrics, frames, audit, submissions=lambda *_: 2)
    for r in rows:
        check(int(r["dispatches"]) == 2 and int(r["readback_bytes"]) == 8976,
              f"Lost a consumer during replacement {r}")
    start = events[-1]["frame"]
    samples = frames-start
    first, final = start//4, (frames-1)//4
    current = final-first+1
    expected = dict(runtime_ticks=final, solver_ticks=final, pose_bindings=samples, pose_bytes=112*samples,
                    solver_leases=current, surface_bindings=samples*2, surface_bytes=8912*samples,
                    feedback_batches=current-int(first == 0), feedback_rows=current,
                    feedback_hits=samples-current)
    check(all(int(counts[k]) == n for k, n in expected.items()), f"Expected {expected}, observed {counts}")
    # Replay the last installed plan in a fresh process, without any watcher.
    log = run(*base, "--frames", "1", "--time", str(final/120), "--readback", root/"replay", cwd=root)
    check("Vulkan errors=0 warnings=0" in log, log)
    for name in SIZES:
        data = (root/"live"/name).read_bytes()
        check(data == (root/"replay"/name).read_bytes(), "Replacement diverged from direct seek "+name)
        if name == "impact.forces.bin":
            _, _, body, observed, generation, tick = struct.unpack_from("<ffIIQQ", data)
            check(observed == 1 and generation and tick == final and body == 0xffffffff, "Stale joint source")
    report = dict(events=events, current=expected, frames=frames, ticks=final, agrees=True)
    save(args.out/"report.json", report)
    print(json.dumps(report))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--player", type=Path, required=True)
    parser.add_argument("--node", default="node")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--fixture", type=Path)
    args = parser.parse_args()
    args.player = args.player.resolve(strict=True)
    args.out = args.out.resolve()
    args.out.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=args.out) as tmp:
        exercise(args, Path(tmp))
