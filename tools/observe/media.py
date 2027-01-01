"""Deterministic RGB preview sheets and silent MP4s. FFmpeg only receives raw pixels on stdin."""
from __future__ import annotations

import contextlib
import functools
from pathlib import Path
import shutil
import subprocess

from PIL import Image, ImageChops, ImageDraw, ImageFont


def encoder(executable: str | None) -> str:
    ffmpeg = executable or shutil.which("ffmpeg")
    if not ffmpeg:
        try:
            import imageio_ffmpeg
            ffmpeg = imageio_ffmpeg.get_ffmpeg_exe()
        except (ImportError, RuntimeError) as exc:
            raise RuntimeError("No local FFmpeg. Set --ffmpeg PATH or use --no-video") from exc
    return ffmpeg


def fit(size, width, height, enlarge=False):
    scale = min(width / size[0], height / size[1])
    if not enlarge:
        scale = min(1., scale)
    return tuple(max(2, 2 * round(n * scale / 2)) for n in size)


def resize(source, size):
    if source is None:
        return None
    if source.size == size:
        return source
    return source.resize(size, Image.Resampling.LANCZOS, reducing_gap=2.)


class Movie:
    def __init__(self, path, ffmpeg, fps, size):
        self.path = path
        self.size = size
        self.log = None
        self.process = None
        self.command = [ffmpeg, "-hide_banner", "-nostdin", "-loglevel", "error", "-n",
                        "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{size[0]}x{size[1]}",
                        "-framerate", str(fps), "-i", "pipe:0", "-an", "-filter_threads", "1",
                        "-vf", "scale=out_color_matrix=bt709:out_range=tv,format=yuv420p",
                        "-c:v", "libx264", "-threads", "2", "-preset", "veryfast", "-crf", "17",
                        "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "iec61966-2-1",
                        "-movflags", "+faststart", str(self.path)]

    def __enter__(self):
        self.log = self.path.with_suffix(".ffmpeg.log").open("xb")
        try:
            self.process = subprocess.Popen(self.command, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                                            stderr=self.log)
        except OSError:
            self.log.close()
            raise
        return self

    def write(self, frame):
        if frame.size != self.size or frame.mode != "RGB":
            raise ValueError(f"Invalid RGB frame for {self.path}")
        try:
            self.process.stdin.write(frame.tobytes())
        except OSError as exc:
            raise RuntimeError(f"FFmpeg write failed. See {self.log.name}") from exc

    def __exit__(self, exc_type, exc_value, tb):
        process = self.process
        try:
            with contextlib.suppress(BrokenPipeError):
                process.stdin.close()
            if exc_type is not None:
                process.kill()
            try:
                status = process.wait(timeout=90)
            except subprocess.TimeoutExpired as exc:
                process.kill()
                process.wait()
                raise RuntimeError(f"FFmpeg timed out. See {self.log.name}") from exc
            if exc_type is None and (status or not self.path.exists() or not self.path.stat().st_size):
                raise RuntimeError(f"FFmpeg failed. See {self.log.name}")
        finally:
            self.log.close()


@functools.lru_cache
def font():
    return ImageFont.load_default(size=14)


HEADER = 26
BG = "#131922"
FG = "#e4ebf6"
ACCENT = "#6ee7c1"
ALERT = "#ffc16a"
LUT = [min(255, i * 4) for i in range(256)] * 3


def labelled(image, size, label, color=FG):
    result = Image.new("RGB", (size[0], size[1] + HEADER), BG)
    draw = ImageDraw.Draw(result)
    if image is not None:
        result.paste(resize(image, size), (0, HEADER))
    else:
        draw.text((8, HEADER + 4), "missing", ALERT, font=font())
    draw.text((8, 4), label, color, font=font())
    return result


def strip(a, b, size, frame, first, second):
    width, height = size
    x, y = resize(a, size), resize(b, size)
    delta = ImageChops.difference(x, y).point(LUT) if x is not None and y is not None else None
    row = Image.new("RGB", (width * 3, height + HEADER), BG)
    for col, (image, title) in enumerate(((x, f"f{frame:06d}   {first}"), (y, second), (delta, "abs RGB x4"))):
        row.paste(labelled(image, size, title, ACCENT if col == 2 else FG), (width * col, 0))
    return row


def comparison(pictures, size, frame, stereo):
    left, right, before_left, before_right = pictures
    row = strip(before_left, left, size, frame, "before L", "after L")
    if not stereo:
        return row
    result = Image.new("RGB", (row.width, row.height * 2))
    result.paste(row)
    result.paste(strip(before_right, right, size, frame, "before R", "after R"), (0, row.height))
    return result


def open_movies(stack, options, size, stereo):
    if options.no_video:
        return {}
    ffmpeg = encoder(options.ffmpeg)
    sizes = {"timeline": fit(size, options.video_width, options.video_width)}
    w, h = fit(size, 560, 420, enlarge=True)
    if stereo:
        sizes["stereo"] = (w * 3, h + HEADER)
    if options.reference:
        sizes["comparison"] = (w * 3, (h + HEADER) * (2 if stereo else 1))
    return {name: stack.enter_context(Movie(options.out / (name + ".mp4"), ffmpeg, options.fps, extent))
            for name, extent in sizes.items()}


def write_movies(movies, pictures, frame, stereo):
    if not movies:
        return
    left, right, *_ = pictures
    movies["timeline"].write(resize(left, movies["timeline"].size))
    size = fit(left.size, 560, 420, enlarge=True)
    if stereo:
        movies["stereo"].write(strip(left, right, size, frame, "left", "right"))
    if "comparison" in movies:
        movies["comparison"].write(comparison(pictures, size, frame, stereo))


def sheets(options, rows, findings, selected, pictures, size, stereo):
    """Re-read only the final selections, independent of the input duration."""
    alerts = {item["frame"] for item in findings
              if item.get("source") != "reference" and not item.get("noImage")}
    columns = min(len(selected), 3)
    height = (len(selected) + columns - 1) // columns
    w, h = fit(size, 384, 300, enlarge=True)
    step = h + HEADER
    keys = Image.new("RGB", (columns * w, height * step), BG)
    eyes = Image.new("RGB", (w * 3, step * len(selected)), BG) if stereo else None
    compare = Image.new("RGB", (w * 3, step * len(selected) * (2 if stereo else 1)), BG) if options.reference else None
    for i, index in enumerate(selected):
        row = rows[index]
        fid = row["frame"]
        pair = pictures(fid)
        mark = fid in alerts
        caption = f"f{fid:06d}    {row['movieSeconds']:.3f}s" + ("    inspect" if mark else "")
        keys.paste(labelled(pair[0], (w, h), caption, ALERT if mark else FG), ((i % columns) * w, (i // columns) * step))
        if eyes:
            eyes.paste(strip(pair[0], pair[1], (w, h), fid, "left", "right"), (0, i * step))
        if compare:
            block = comparison(pair, (w, h), fid, stereo)
            compare.paste(block, (0, i * block.height))
    for name, sheet in (("keyframes", keys), ("stereo", eyes), ("comparison", compare)):
        if sheet:
            sheet.save(options.out / (name + ".png"), compress_level=2)
