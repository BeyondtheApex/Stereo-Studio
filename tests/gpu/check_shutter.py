"""Validate the real window, foreground hand and delayed camera in one player session."""
import argparse
from pathlib import Path
import re
import tempfile

from check_deferred import images, require, run


def exercise(native, cases, out, progressive=False):
    extra = ["--progressive"] if progressive else []
    log = run([native, native.parent, cases, out, *extra], out / "shutter.log")
    lag = 29 if progressive else 24
    require(f"joint frames=36 steps=46 trigger=6 lag={lag} " in log, log[-1200:])
    require(log.count("gpu_output_rebind ") == 1, "Unexpected pipeline reconstruction")
    require(log.count("gpu_algorithm_rebind ") == int(progressive), "Unexpected algorithm reconstruction")
    if progressive:
        frozen = re.findall(r"gpu_frozen frame=(\d+) capture=(\d+) .*? source=(\d+) begin=(\d+) end=(\d+)", log)
        require([int(i) for i, capture, *_ in frozen if int(capture)] == [6, 9, 13], "Unexpected exposures")
        stages = [(int(i), int(source), int(begin), int(end)) for i, _, source, begin, end in frozen
                  if int(end) > int(begin)]
        require(stages and stages[0] == (30, 6, 0, 1) and all(s[1] == 6 for s in stages), stages)
    rows = re.findall(r"gpu_outputs frame=(\d+) pipelines=(\d+) views=(\d+) batches=(\d+) submissions=1 "
                      r".*? read_bytes=(\d+)", log)
    require([int(row[0]) for row in rows] == list(range(36)), "Wrong projection count or submissions")
    for i, pipelines, views, batches, n in rows:
        inspect = progressive and int(i) in (6, 24)
        require((int(pipelines), int(views), int(batches)) == (2 + progressive, 3 + inspect, 2 + inspect), rows)
        # On the two inspected frames read pair, camera display, swapchain
        # and camera linear. The scheduled encoder reads frame 6 at drain.
        units = {6: 6 if progressive else 8, 24: 6}.get(int(i), 0)
        require(int(n) == 320 * 180 * 4 * units, (i, n))
    delayed = images(out / "delayed")
    require(list(delayed) == [6] and delayed == images(out / "oracle"),
            "Saved image, world version or camera metadata changed")
    version, stamp, _ = delayed[6]
    require(version == (1 << 40) + 6 and stamp["physicsTick"] == 8 and
            abs(stamp["sampleSeconds"] - 6 / 90) < 1e-9 and
            abs(stamp["displaySeconds"] - 6 / 90) < 1e-9, (version, stamp))
    print(log.split("joint frames=")[-1].splitlines()[0], "EXR, DNG and PNG match the shutter frame")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native", type=Path, required=True)
    parser.add_argument("--cases", type=Path, required=True)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--progressive", action="store_true")
    args = parser.parse_args()
    paths = args.native.resolve(), args.cases.resolve()
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
        exercise(*paths, args.output.resolve(), args.progressive)
    else:
        with tempfile.TemporaryDirectory(prefix="studio-shutter-") as folder:
            exercise(*paths, Path(folder), args.progressive)
