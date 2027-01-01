"""Check the foreground and camera subsets against a shared-output control."""
import argparse
import csv
from functools import partial
import hashlib
from pathlib import Path
import re
import tempfile

from check_deferred import images, require, run

PLANE = 320 * 180 * 8


def exercise(player, cases, out, *, without_solver=False):
    control = None
    display = None
    for label, program, flags in (
        ("shared", "encoder", ["--photo-hz", 15]),
        ("independent", "camera-only", ["--photo-hz", 15]),
        ("authored", "camera-fixed", []),
        ("idle", "camera-fixed", ["--no-capture"]),
        ("offline", "camera-fixed", ["--exact", "--photo-hz", 17]),
        ("throttled", "camera-fixed", ["--photo-every", 1, "--disk-mib-s", 1]),
    ):
        folder = out / label
        folder.mkdir()
        cmd = [player, "--headless", "--validate", "--size", "320x180", "--shadow", 256,
               "--program", cases / (program + ".ir.json"), "--fps", 90, "--rate", 120,
               "--workers", 4, "--pipeline-simulation", "--frames", 36,
               "--shot", folder / "display.png", "--metrics", folder / "frames.csv"]
        if label != "idle":
            cmd.extend(["--capture", folder / "photos"])
        log = run([*cmd, *flags], folder / "run.log")
        require("Vulkan errors=0 warnings=0" in log, "GPU diagnostic during " + label)
        with (folder / "frames.csv").open(newline="", encoding="utf-8-sig") as stream:
            rows = list(csv.DictReader(stream))
        if without_solver:
            require("physics=inactive" in log and "physics steps=0 " in log, "Unexpected solver traffic")
        require(len(rows) == (42 if label == "offline" else 36) and
                sum(int(r["presented"]) for r in rows) == 36 and
                sum(int(r["sim_steps"]) for r in rows) == (0 if without_solver else 46) and
                int(rows[-1]["tick"]) == 46, "World or display advanced twice")
        screens = [hashlib.sha256((folder / f).read_bytes()).digest()
                   for f in ("display.png", "display-right.png")]
        if display is None:
            display = screens
        require(screens[0] != screens[1] and screens == display, "Display changed during " + label)
        captures = images(folder / "photos") if label != "idle" else {}
        if label in ("shared", "independent", "authored"):
            if control is None:
                control = captures
            expected_frames = list(range(0, 36, 6))
            if list(captures) != expected_frames or captures != control:
                # A temporary output directory is removed on failure. Preserve
                # enough evidence to separate rejected frames from changed pixels.
                changed = [k for k in captures if k in control and control[k] != captures[k]]
                counters = [s for s in log.splitlines() if s.startswith(
                    ("camera_clock ", "encoder_submitted=", "frozen_camera ", "photos submitted="))]
                submitted = [i for i,r in enumerate(rows) if int(r["render_readback_bytes"]) >=
                             PLANE * (1 + (i == len(rows)-1))]
                raise AssertionError(f"Camera demand during {label}, expected {expected_frames}, "
                                     f"saved {list(captures)}, submitted {submitted}, changed {changed}, "
                                     f"control {list(control)}. " + " | ".join(counters))
        if label == "throttled":
            require(0 < len(captures) < 36, "Missing rejection before recording")
        if label == "offline":
            require(list(captures) == [0, 6, 12, 18, 25, 31, 37], "Wrong mixed-frequency ordering")
        markers = re.findall(r"gpu_outputs frame=(\d+) pipelines=2 views=(\d+) batches=(\d+) "
                             r"submissions=1 draws=(\d+) .*?read_bytes=(\d+)", log)
        require(len(markers) == len(rows), "Missing graph telemetry")
        views = draws = 0
        for i, (values, row) in enumerate(zip(markers, rows)):
            written = i in captures
            presented = bool(int(row["presented"]))
            if not presented:
                require(written, "Unobserved offscreen render")
                expected = 1, 1, 4
            else:
                expected = (3, 2, 7 + int(label == "shared")) if written or label == "shared" else (2, 1, 5)
            actual = tuple(map(int, values))
            size = PLANE * (written + (i == len(rows) - 1))
            require(actual == (i, *expected, size) and int(row["render_readback_bytes"]) == size,
                    (label, i, expected, actual, size))
            views += actual[1]
            draws += actual[3]
        print(label, len(captures), "saved,", views, "views,", draws, "draws")


def compare_eyes(before, player, cases, out):
    # Diagnostic only. Never time the two-build comparison with this
    # additional readback of both eyes at every display sample.
    reference = None
    for label, app in (("before", before), ("after", player)):
        folder = out / label
        folder.mkdir()
        log = run([app, "--headless", "--validate", "--size", "320x180", "--shadow", 256,
                   "--fps", 90, "--rate", 120, "--frames", 108, "--workers", 4,
                   "--pipeline-simulation", "--program", cases / "camera-only.ir.json", "--photo-hz", 15,
                   "--capture", folder / "camera", "--sequence", folder / "eyes", "--every", 1,
                   "--metrics", folder / "frames.csv"], folder / "run.log")
        require("Vulkan errors=0 warnings=0" in log, "Validation diagnostic")
        eyes = {p.name: hashlib.sha256(p.read_bytes()).digest() for p in (folder / "eyes").rglob("*.png")}
        require(len(eyes) == 216, "Missing eye readbacks")
        photos = images(folder / "camera")
        require(list(photos) == list(range(0, 108, 6)), "Missing camera output")
        if reference is None:
            reference = eyes, photos
        require((eyes, photos) == reference, "Display, lens output or camera metadata differs between builds")
    print("216 eye images and all files of 18 camera samples match")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--player", type=Path, required=True)
    parser.add_argument("--cases", type=Path, required=True)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--without-solver", action="store_true")
    parser.add_argument("--before", type=Path, help="Compare all eye images against this frozen player instead")
    args = parser.parse_args()
    paths = args.player.resolve(), args.cases.resolve()
    verify = partial(exercise, without_solver=args.without_solver)
    if args.before:
        paths = (args.before.resolve(), *paths)
        verify = compare_eyes
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
        verify(*paths, args.output.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="studio-demand-") as folder:
            verify(*paths, Path(folder))
