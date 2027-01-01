"""Read locally rendered PNG pairs and measure their displayed RGB (no tone mapping here)."""
from __future__ import annotations

from dataclasses import dataclass
import json
import math
from pathlib import Path
import re

import numpy as np
from PIL import Image, ImageChops


@dataclass
class Frame:
    id: int
    left: Path | None = None
    right: Path | None = None
    time: float | None = None
    version: int | None = None
    timing: dict | None = None
    shutter: dict | None = None
    submission: int | None = None
    depth: Path | None = None
    depth_declared: bool = False


@dataclass
class Source:
    path: Path
    frames: dict[int, Frame]
    gaps: list[dict]

    @classmethod
    def open(cls, path: Path) -> Source:
        path = path.resolve(strict=True)
        if not path.is_dir():
            raise ValueError(f"Expected a local directory: {path}")
        frames, gaps = {}, []
        manifest = path / "manifest.jsonl"
        if manifest.is_file():
            with manifest.open(encoding="utf-8") as lines:
                for number, text in enumerate(lines, 1):
                    try:
                        entry = json.loads(text)
                        fid = entry["frame"]
                        if type(fid) is not int or fid < 0:
                            raise ValueError("expected a nonnegative integer frame")
                        index = entry.get("index")
                        if "index" in entry and (type(index) is not int or index<0):
                            raise ValueError("expected a nonnegative submission index")
                        if entry["status"] != "written":
                            gap = {"kind":"capture_gap","frame":fid,"status":entry["status"],"index":index,"line":number}
                            if entry["status"]=="gaps":
                                count = entry.get("count")
                                if type(count) is not int or count<=0:
                                    raise ValueError("expected a positive grouped gap count")
                                gap.update({k:entry[k] for k in ("count","lastFrame","dropped","invalid") if k in entry})
                            gaps.append(gap)
                            continue
                        if fid in frames:
                            raise ValueError(f"duplicate written frame {fid}, use one sequence per take")
                        if "left.png" not in entry["files"]:
                            gaps.append({"kind": "missing_preview", "frame": fid, "line": number, "index":index})
                            continue
                        bundle = (path / entry["path"]).resolve()
                        if not bundle.is_relative_to(path):
                            raise ValueError("preview path outside take")
                        timestamp = float(entry["timeSeconds"])
                        if not math.isfinite(timestamp):
                            raise ValueError("non-finite timeSeconds")
                        frames[fid] = Frame(fid, bundle / "left.png",
                                            bundle / "right.png" if "right.png" in entry["files"] else None,
                                            timestamp, entry.get("version"), entry.get("timing"),
                                            entry.get("shutter"), entry.get("index"),
                                            bundle / "linear.exr" if entry.get("depthMeters") is True
                                            and "linear.exr" in entry["files"] else None,
                                            entry.get("depthMeters") is True)
                    except (KeyError, ValueError, TypeError) as exc:
                        raise ValueError(f"{manifest}:{number}: {exc}") from exc
        else:
            for item in path.iterdir():
                match = re.fullmatch(r"f([0-9]+)(-right)?\.png", item.name, re.I)
                if not match or not item.is_file():
                    continue
                fid = int(match[1])
                frame = frames.setdefault(fid, Frame(fid))
                eye = "right" if match[2] else "left"
                if getattr(frame, eye):
                    raise ValueError(f"duplicate {eye} frame {fid} in {path}")
                setattr(frame, eye, item)
            for fid in list(frames):
                if frames[fid].left is None:
                    gaps.append({"kind": "missing_left", "frame": fid, "right": frames.pop(fid).right.name})
        if not frames:
            raise ValueError(f"No f000000.png or written left PNG previews in {path}")
        return cls(path, dict(sorted(frames.items())), gaps)

    def read(self, frame: Frame, eye: str, size: tuple[int, int] | None = None) -> Image.Image | None:
        file = getattr(frame, eye)
        if file is None:
            return None
        if not file.resolve().is_relative_to(self.path):
            raise ValueError(f"File outside input directory: {file}")
        try:
            with Image.open(file, formats=["PNG"]) as image:
                if size and image.size != size:
                    raise ValueError(f"{file}: expected {size[0]}x{size[1]}, got {image.width}x{image.height}")
                if image.mode not in ("RGB", "RGBA"):
                    raise ValueError(f"{file}: expected RGB or RGBA PNG, got {image.mode}")
                return image.convert("RGB")
        except OSError as exc:
            raise ValueError(f"{file}: PNG decode failed: {exc}") from exc


def difference(a: Image.Image, b: Image.Image) -> dict:
    """Full source pixels. No resizing, alignment, gamma transform or alpha comparison."""
    histogram = np.array(ImageChops.difference(a, b).histogram(), dtype=np.int64).reshape(3, 256)
    pixels = a.width * a.height
    return {"mae": float((histogram @ np.arange(256)).sum() / (765 * pixels)),
            "peak": int(np.flatnonzero(histogram.sum(axis=0))[-1]),
            "changedChannels": int(3 * pixels - histogram[:, 0].sum())}


def sample_size(size: tuple[int, int]) -> tuple[int, int]:
    scale = min(1, 320 / max(size))
    return tuple(max(1, round(d * scale)) for d in size)


def sample(image: Image.Image) -> np.ndarray:
    scaled = image.resize(sample_size(image.size), Image.Resampling.BOX)
    return np.asarray(scaled, dtype=np.float32) / 255


def dominant_tile(values: np.ndarray, size: tuple[int, int]) -> tuple[float, list[int]]:
    """Return the largest mean reversal and its half-open source-pixel rectangle."""
    h, w = values.shape
    xs = np.linspace(0, w, min(w, 8) + 1, dtype=int)
    ys = np.linspace(0, h, min(h, 6) + 1, dtype=int)
    totals = np.add.reduceat(np.add.reduceat(values, ys[:-1], axis=0), xs[:-1], axis=1)
    means = totals / (np.diff(ys)[:, None] * np.diff(xs)[None, :])
    j, i = np.unravel_index(np.argmax(means), means.shape)
    x = np.rint(xs * size[0] / w).astype(int)
    y = np.rint(ys * size[1] / h).astype(int)
    return float(means[j, i]), [int(x[i]), int(y[j]), int(x[i + 1]), int(y[j + 1])]


class Temporal:
    """Hold two analysis samples and one exact previous image per eye."""

    def __init__(self, eye: str, config, findings: list[dict]):
        self.eye = eye
        self.config = config
        self.findings = findings
        self.previous: Image.Image | None = None
        self.samples: list[tuple[dict, np.ndarray]] = []
        self.repeats = 0
        self.repeat_start = 0

    def update(self, image: Image.Image, row: dict) -> None:
        config = self.config
        fid = row["frame"]
        if self.samples and self.samples[-1][0].get("submission",self.samples[-1][0]["frame"]) + config.frame_step != row.get("submission",fid):
            self.previous = None
            self.samples.clear()
            self.repeats = 0
        data = sample(image)
        luma = data @ np.array([.2126, .7152, .0722], dtype=np.float32)
        stats = row[self.eye] = {"meanY": float(luma.mean()), "darkFraction": float((luma <= config.black).mean()),
                                 "sameAsPrevious": False, "reversal": None, "tileReversal": None}
        if stats["darkFraction"] >= .995 and stats["meanY"] <= config.black:
            self.findings.append({"kind": "black", "eye": self.eye, "frame": fid, "meanY": stats["meanY"]})
        if self.samples:
            previous = self.samples[-1][1]
            stats["stepMAE"] = float(np.abs(data - previous).mean())
            if np.array_equal(data, previous) and not ImageChops.difference(self.previous, image).getbbox():
                stats["sameAsPrevious"] = True
                if not self.repeats:
                    self.repeat_start=self.samples[-1][0]["frame"]
                self.repeats += 1
                if self.repeats + 1 >= config.repeat_frames:
                    self.findings.append({"kind": "repeated", "eye": self.eye, "frame": fid,
                                          "first": self.repeat_start,
                                          "length": self.repeats + 1})
            else:
                self.repeats = 0
        if len(self.samples) == 2:
            # The triangle excess is zero for monotone ramps, positive only at temporal extrema.
            (first, a), (middle, b) = self.samples
            reversal = .5 * (np.abs(b - a) + np.abs(data - b) - np.abs(data - a))
            reversal = np.maximum(0, reversal.mean(axis=2))
            average = float(reversal.mean())
            peak, rectangle = dominant_tile(reversal, image.size)
            middle[self.eye].update(reversal=average, tileReversal=peak, tileXYXY=rectangle)
            if average >= config.flash or peak >= config.flash_tile:
                times = [s["sourceSeconds"] for s in (first, middle, row)]
                self.findings.append({"kind": "high_frequency", "eye": self.eye, "frame": middle["frame"],
                                      "neighbors": [first["frame"], fid], "reversal": average,
                                      "timeBasis": middle["timeBasis"], "sampleSeconds": times,
                                      "windowSeconds": times[2] - times[0] if times[0] < times[1] < times[2] else None,
                                      "tileReversal": peak, "tileXYXY": rectangle})
            self.samples.pop(0)
        self.previous = image
        self.samples.append((row, data))
