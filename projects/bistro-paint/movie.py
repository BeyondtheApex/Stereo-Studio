"""Capture the complete 30-second route and verify the encoded frames against native readbacks."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

import project

SAMPLES = [*range(0, 1800, 150), 1799]


def check_movie(path: Path, frames: int):
    import imageio_ffmpeg

    count, seconds = imageio_ffmpeg.count_frames_and_secs(str(path))
    if count != frames or abs(seconds - frames/60) > .01:
        raise ValueError(f"Unexpected duration in {path}: {count} frames, {seconds} seconds")


def encoder():
    return ["-an", "-c:v", "libx264", "-threads", "8", "-preset", "fast", "-crf", "15",
            "-pix_fmt", "yuv420p", "-color_primaries", "bt709", "-color_trc", "iec61966-2-1",
            "-colorspace", "bt709", "-movflags", "+faststart"]


def record(source: Path, root: Path, stock: bool, *, night=False):
    import imageio_ffmpeg
    import numpy as np
    from video import decode_check

    cache, plan = project.prepare_plan(source, root, stock=stock, night=night)
    mode = "night" if night else "stock" if stock else "paint"
    title = mode + "-route"
    folder = project.shot(cache, plan, title, "route", warmup=48, frames=1800,
                          capture=",".join(map(str, SAMPLES)))
    config = json.loads((folder / "input.json").read_bytes())
    settings = json.loads((folder / "plan.settings.json").read_bytes())
    if config["fps"] != 60 or config["vr"] or config["debug"]:
        raise ValueError("The MP4 export expects a mono 60 Hz plan")
    size = config["width"] * config["height"] * 4
    results = cache / "results"
    results.mkdir(exist_ok=True)
    output = results / f"{title}.mp4"
    if shutil.disk_usage(cache).free < size * 1800 + 1_000_000_000:
        raise OSError("Not enough space for temporary uncompressed frames")
    ff = imageio_ffmpeg.get_ffmpeg_exe()
    with tempfile.TemporaryDirectory(dir=cache, prefix="movie-") as tmp:
        stage = Path(tmp)
        temp = stage / "capture.mp4"
        # A separate replay exports all frames. Retain only the 13 lossless
        # checkpoints of the first replay to compare the encoded video against.
        grab = dict(config, output=str(stage), capture=list(range(config["warmup"], config["frames"])))
        (stage / "input.json").write_text(json.dumps(grab), encoding="utf-8")
        with (folder / "capture.log").open("w") as log:
            subprocess.run([cache / "build/bin/bistro.exe", stage / "input.json"], cwd=stage,
                           stdout=log, stderr=subprocess.STDOUT, check=True, timeout=900)
        r = json.loads((stage / "run.json").read_bytes())
        if (r["errors"] or r["warnings"] or r["gpu"]["submissions"] != config["frames"]
                or r["gpu"]["hostCopies"] != size*len(grab["capture"])):
            raise RuntimeError("Incomplete route readback")
        print("Encoding", title, flush=True)
        cmd = [ff, "-hide_banner", "-loglevel", "error", "-f", "rawvideo", "-pixel_format", "rgba",
               "-s:v", f"{config['width']}x{config['height']}", "-framerate", "60", "-i", "pipe:0",
               "-vf", "scale=out_color_matrix=bt709", *encoder(), str(temp)]
        deltas = []
        with subprocess.Popen(cmd, stdin=subprocess.PIPE) as proc:
            try:
                for index in grab["capture"]:
                    file = f"{index}-image.bin"
                    data = (stage / file).read_bytes()
                    if len(data) != size:
                        raise ValueError(f"Incomplete frame {index}")
                    if index in config["capture"]:
                        a = np.fromfile(folder / file, dtype=np.uint8).astype(np.int16)
                        deltas.append(float(np.mean(np.abs(a - np.frombuffer(data, np.uint8)))))
                    proc.stdin.write(data)
            finally:
                proc.stdin.close()
        if proc.returncode or max(deltas) > .1:
            raise RuntimeError(f"Replay mismatch or encoder failure ({proc.returncode}, {max(deltas)})")
        check_movie(temp, 1800)
        temp.replace(output)
    # Reuse the native host's actual FFmpeg decoder test on all checkpoints.
    checks = decode_check(cache, mode, config)
    report = dict(frames=1800, fps=60, maxReplayError=max(deltas), decoded=checks,
                  plan=config["planSha256"], parameters=config["parametersSha256"],
                  paintSha256=settings.get("paintSha256"), sha256=project.digest(output))
    output.with_suffix(".json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(output, "decoded luma MAE", round(checks["lumaMAE"], 3), flush=True)
    return output, report


def pair(root: Path, left: Path, right: Path, *, night=False):
    import imageio_ffmpeg

    out = root / "results" / ("day-vs-night.mp4" if night else "stock-vs-paint.mp4")
    graph = ("[0:v]scale=1280:720:flags=lanczos[a];[1:v]scale=1280:720:flags=lanczos[b];"
             "[a][b]hstack=inputs=2[out]")
    with tempfile.TemporaryDirectory(dir=root, prefix="pair-") as tmp:
        target = Path(tmp) / "pair.mp4"
        subprocess.run([imageio_ffmpeg.get_ffmpeg_exe(), "-hide_banner", "-loglevel", "error",
                        "-i", str(left), "-i", str(right), "-filter_complex", graph, "-map", "[out]",
                        *encoder(), str(target)], check=True, timeout=900)
        check_movie(target, 1800)
        target.replace(out)
    print(out)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--source", type=Path, default=project.DEFAULT_SOURCE)
    p.add_argument("--root", type=Path, default=project.DEFAULT_ROOT)
    p.add_argument("--night", action="store_true", help="Render the night route in its own cache")
    p.add_argument("--pair", action="store_true", help="Export stock vs paint, or daytime vs night with --night")
    args = p.parse_args()
    source, root = args.source.resolve(), args.root.resolve()
    project.configure(source)
    paint, report = record(source, root, False, night=args.night)
    if args.pair:
        control_path, control = record(source, root, not args.night)
        if report["parameters"] != control["parameters"]:
            raise ValueError("The two videos used different camera trajectories")
        pair(root / "night" if args.night else root, control_path, paint, night=args.night)


if __name__ == "__main__":
    main()
