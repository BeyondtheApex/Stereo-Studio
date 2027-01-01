"""Reconstruct a camera from frozen geometry after replacing the live scene."""
import argparse
from pathlib import Path
import re
import tempfile

from check_deferred import images, require, run


def check(native, cases, out, mixed=False, routes=False):
    if routes:
        log = run([native, native.parent, cases, out, "--routes"], out / "routes.log")
        rows = re.findall(r"retained_views=(\w+) views=(\d+) batches=(\d+) "
                          r"bytes=(\d+) coverage=(\d+) read=(\d+)", log)
        require([r[:3] for r in rows] == [("auto", "2", "1"), ("disabled", "2", "2"),
                                          ("strict", "3", "2")], log[-1200:])
        for name, views, batches, total, coverage, read in rows:
            require(int(total) > int(coverage) >= int(views) * 4 * 320 * 180 * 12 and
                    int(read) == 2 * 320 * 180 * 12, (name, views, batches, total, coverage, read))
            print(name, views, batches, total, coverage, read)
        return

    extra = ["--mixed"] if mixed else []
    log = run([native, native.parent, cases, out, *extra], out / "frozen.log")
    summary = re.search(r"delayed frames=(\d+) captures=8 replays=6 copy_bytes=(\d+) "
                        r"asset_bytes=(\d+) storage_bytes=(\d+) peak=(\d+) "
                        r"max_lag=(\d+) pinned=(\d+)", log)
    require(summary and "stages=16 submissions=10 paused=1" in log, log[-1200:])
    frames, copied, assets, storage, peak, lag, pinned = map(int, summary.groups())
    require(assets > 0 and storage > copied > 0 and peak >= assets + storage and
            lag >= 21 and 2 <= pinned <= 6, summary.groups())
    rows = re.findall(r"gpu_outputs frame=(\d+) pipelines=2 views=(\d+) batches=(\d+) submissions=1 "
                      r".*? read_bytes=(\d+)", log)
    require([int(i) for i, *_ in rows] == list(range(frames)), "Presentation was interrupted")
    require(rows[3][1:] == ("2", "1", "0"), "Unrequested camera rasterized at freeze time")
    require(rows[5][1:] == ("2", "1", str(320 * 180 * 8)), "Missing delayed camera read")
    require("manual_depth=230400" in log and int(rows[-1][-1]) == 320 * 180 * 12,
            "Missing paired raw color and depth after a program replacement")
    delayed = images(out / "delayed")
    require(list(delayed) == [6, 26] and delayed == images(out / "oracle"),
            "Delayed exposure pixels, world version or metadata changed")
    for i, generation, origin in [(6, 1, 0), (26, 2, 22)]:
        version, stamp, _ = delayed[i]
        require(version == (generation << 40) + i and stamp["physicsTick"] == (i - origin) * 120 // 90 and
                abs(stamp["sampleSeconds"] - (i - origin) / 90) < 1e-9 and
                abs(stamp["displaySeconds"] - (i - origin) / 90) < 1e-9, (version, stamp))
    print(summary.group(), "EXR, DNG and PNG match the immediate reference")
    return copied, delayed


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native", type=Path, required=True)
    parser.add_argument("--cases", type=Path, required=True)
    parser.add_argument("--output", type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--mixed", action="store_true")
    mode.add_argument("--routes", action="store_true")
    args = parser.parse_args()
    paths = args.native.resolve(), args.cases.resolve()
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
        check(*paths, args.output.resolve(), args.mixed, args.routes)
    else:
        with tempfile.TemporaryDirectory(prefix="studio-camera-") as folder:
            check(*paths, Path(folder), args.mixed, args.routes)
