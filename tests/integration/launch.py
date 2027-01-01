"""Verify option admission before device creation and execute both supported paths."""
import argparse
import csv
import json
from pathlib import Path
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/compute"))
from playback import check, require, run


def reject(player, program, flags, message):
    # Device 255 makes the ordering observable even on a host with several GPUs.
    log = run(player, "--headless", "--program", program, "--device", 255, *flags, reject=message)
    require("device=" not in log and "start extent=" not in log, "Invalid options reached the device")


def records(path):
    with path.open(encoding="utf-8-sig", newline="") as stream:
        return list(csv.DictReader(stream))


def exercise(player, node, out, visual=False):
    scene = ROOT / "authoring/studio.ir.json"
    if visual:
        scene = out / "visual.ir.json"
        run(node, ROOT / "authoring/build.mjs", "--out", scene, ROOT / "tests/runtime/Visual.ts")
    program = out / "buffers.ir.json"
    run(node, ROOT / "authoring/build.mjs", "--out", program, ROOT / "tests/compute/buffers.ts")
    unused = out / "unused"
    reject(player, scene, ["--readback", unused], "No compute readbacks")
    for first, last in [("--loop", "--no-loop"), ("--no-loop", "--loop")]:
        reject(player, scene, [first, "--frames", 3, last], "--loop conflicts with --no-loop")
    # Explicit zero or the default value is still a request.
    examples = [
        ["--actors", unused], ["--events", unused], ["--save-program", unused],
        ["--spv", unused], ["--preset", "missing"], ["--time", 0], ["--fps", 90],
        ["--rate", 120], ["--workers", 0], ["--view", "left"], ["--size", "1280x720"],
        ["--no-capture"], ["--loop"], ["--no-loop"], ["--exact"], ["--watch"],
        ["--paused"], ["--pipeline-simulation"], ["--interpolate-physics"],
    ]
    for flags in examples:
        reject(player, program, [*flags, "--readback", unused], "scene option " + flags[0])
    reject(player, program, ["--frames", 3, "--warmup", 1], "--warmup requires --metrics")
    require(not unused.exists(), "An invalid launch wrote an output")

    runtime = out / "live.ir.json"
    source = "VisualStartup.ts" if visual else "startup.ts"
    run(node, ROOT / "authoring/build.mjs", "--out", runtime, ROOT / "tests/runtime" / source)
    for stream in ("steps","device","calibration","outputs"):
        target=out/("trace.csv."+stream+".csv")
        target.write_bytes(b"keep")
        reject(player,runtime,["--profile","--preset","live","--metrics",out/"trace.csv",
                               "--events",target],"Diagnostic paths must be distinct")
        require(target.read_bytes()==b"keep","Overwrote a diagnostics stream during admission")

    result = out / "words"
    metrics = out / "cost.csv"
    log = run(player, "--headless", "--program", program, "--profile", "--validate", "--frames", 5,
              "--readback", result, "--warmup", 2, "--metrics", metrics)
    require("compute frames=5 " in log and "Vulkan errors=0 warnings=0" in log, log)
    require([int(r["frame"]) for r in records(metrics)] == [2, 3, 4], "Warmup changed the frame schedule")
    check(result, 131, 5)

    duration = json.loads(scene.read_bytes())["duration"]
    for loop in (False, True):
        actors = out / ("repeat.csv" if loop else "continue.csv")
        log = run(player, "--headless", "--program", scene, "--frames", 3, "--size", "256x144",
                  "--shadow", 257, "--time", duration - .05, "--fps", 20, "--workers", 0,
                  "--actors", actors, "--loop" if loop else "--no-loop", "--no-capture", "--validate")
        require("Vulkan errors=0 warnings=0" in log, log)
        samples = records(actors)
        require(len(samples) == 3, "Wrong loop sample count")
        for i, sample in enumerate(samples):
            expected = (i - 1) * .05 + (0 if i and loop else duration)
            require(abs(float(sample["time_s"]) - expected) < 1e-6, "Loop time changed")
            require(int(sample["epoch"]) == (2 if i and loop else 1), "Wrong playback generation")
    print("Both scene loop choices and compute readback passed. Rejected incompatible options before the device.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--player", type=Path, required=True)
    parser.add_argument("--node", default="node")
    parser.add_argument("--provider", choices=("MODULE", "BUILTIN", "NONE"), default="MODULE")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="studio-launch-") as temp:
        exercise(args.player.resolve(), args.node, Path(temp), args.provider == "NONE")
