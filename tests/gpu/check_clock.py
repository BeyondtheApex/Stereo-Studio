"""Exercise non-integral camera/display cadence in the same physical studio."""
import argparse
import csv
import math
from pathlib import Path
import re
import tempfile

from check_deferred import images, require, run


def exercise(player, program, out, *, without_solver=False):
    args = [player, "--program", program, "--headless", "--validate", "--pipeline-simulation",
            "--workers", 4, "--size", "320x180", "--shadow", 256, "--fps", 90, "--rate", 120,
            "--frames", 36, "--photo-hz", 17]
    for kind, exact in (("live", False), ("exact", True)):
        source = out / (kind + ".csv")
        log = run([*args, "--metrics", source, "--capture", out / kind,
                   *(["--exact"] if exact else [])], out / (kind + ".log"))
        require("Vulkan errors=0 warnings=0" in log and
                "encoder_submitted=7 accepted=7 rejected=0 cancelled=0 pending=0" in log, log[-1200:])
        with source.open(newline="", encoding="utf-8-sig") as stream:
            frames = list(csv.DictReader(stream))
        if without_solver:
            require("physics=inactive" in log and "physics steps=0 " in log, "Unexpected solver traffic")
        steps = 0 if without_solver else 46
        require(len(frames) == (42 if exact else 36) and
                sum(int(x["presented"]) for x in frames) == 36 and
                sum(int(x["sim_steps"]) for x in frames) == steps and int(frames[-1]["tick"]) == 46,
                "A camera or view changed the number of fixed steps")
        photos = images(out / kind)
        slots = [i for i, row in enumerate(frames) if int(row["photo"])]
        require(list(photos) == slots and len(slots) == 7, "Missing shutter or display samples")
        late = []
        for order, (i, (version, timing, _)) in enumerate(photos.items()):
            frame = frames[i]
            deadline = order / 17
            time = deadline if exact else math.ceil(order * 90 / 17) / 90
            late.append(time - deadline)
            require(abs(timing["sampleSeconds"] - time) < 1e-9 and
                    version == int(frame["version"]) and
                    timing["physicsTick"] == int(frame["tick"]) == math.floor(time * 120 + 1e-8),
                    (i, timing))
            require(("displaySeconds" in timing) == bool(int(frame["presented"])) ==
                    (order == 0 or not exact), "Camera sample borrowed a display timestamp")
        clock = re.search(r"camera_clock requests=7 periodic=(\d+) .*? skipped=0 max_delay_ms=([\d.e+-]+)", log)
        require(clock and int(clock[1]) == (0 if exact else 7) and
                abs(float(clock[2]) - max(late) * 1000) < 1e-4, "Incorrect shutter delay")
        require(all(int(r["render_readback_bytes"]) == (320 * 180 * 8 if i in photos else 0)
                    for i, r in enumerate(frames)), "Unexpected camera transfer")
        print(kind, f"display=36 steps={steps} sample frames", slots, "max delay ms", max(late) * 1000)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--player", type=Path, required=True)
    parser.add_argument("--program", type=Path, required=True)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--without-solver", action="store_true")
    args = parser.parse_args()
    paths = args.player.resolve(), args.program.resolve()
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
        exercise(*paths, args.output.resolve(), without_solver=args.without_solver)
    else:
        with tempfile.TemporaryDirectory(prefix="studio-cadence-") as folder:
            exercise(*paths, Path(folder), without_solver=args.without_solver)
