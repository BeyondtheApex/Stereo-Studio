"""Independently compare a stereo temporal exposure against instantaneous OpenEXR inputs.

The motion, lighting and simulation in the reference render must be the same.
This command never runs or imports any part of the engine. Exit status 0 is
a match, 1 is a pixel mismatch, and 2 means the evidence could not be used.
"""
from __future__ import annotations

import argparse
from bisect import bisect_left, bisect_right
import json
import math
from pathlib import Path
import sys

import numpy as np
import OpenEXR


def require(ok, message):
    if not ok:
        raise ValueError(message)


def records(path, strict=False):
    with (path/"manifest.jsonl").open(encoding="utf-8") as stream:
        for index, line in enumerate(stream):
            item = json.loads(line)
            if strict:
                require(item["index"] == index, f"{path}: expected submission {index}, got {item['index']}")
                require(item["status"] == "written", f"{path}: gap at submission {item['index']}")
            if item["status"] == "written":
                yield item


def image(path, item):
    folder = (path/item["path"]).resolve()
    require(folder.parent == path.resolve(), "EXR bundle is outside the take")
    require("linear.exr" in item["files"] and not (item.get("nonFiniteSamples") or item.get("invalidDepth")),
            f"{folder}: missing EXR or sanitized non-finite values")
    require(json.loads((folder/"frame.json").read_text(encoding="utf-8")) == item,
            f"{folder}: frame.json and manifest disagree")
    return folder/"linear.exr"


def read(path, row, *, sample=None, exposure=False):
    result = OpenEXR.File(str(path), separate_channels=True)
    require(len(result.parts) == row["layers"] == len(row["eyes"]), f"{path}: expected {row['eyes']}")
    time = row["timeSeconds"] if sample is None else sample["seconds"]
    timing = row["timing"] if sample is None else sample
    for name, part in zip(row["eyes"], result.parts):
        head = part.header
        require(head["view"] == head["name"] == name, f"{path}: wrong eye {name}")
        require(head["studioColorSpace"] == "scene-linear sRGB D65", f"{path}: wrong RGB space")
        require(abs(float(np.asarray(head["studioTimeSeconds"]).item()) - time) <= 1.e-8,
                f"{path}: {name} reference time does not match {time:.17g}")
        require(abs(float(np.asarray(head["studioSampleSeconds"]).item()) - time) <= 1.e-8,
                f"{path}: {name} exposure time does not match {time:.17g}")
        tick = timing.get("physicsTick", timing.get("tick"))
        if tick is not None:
            require(head.get("studioPhysicsTick") == str(tick), f"{path}: {name} physics tick differs from {tick}")
        if "animationSeconds" in timing:
            actual = np.asarray(head["studioAnimationSeconds"]).item()
            require(abs(actual-timing["animationSeconds"]) <= 1.e-8, f"{path}: {name} animation time differs")
        if exposure:
            sh = row["shutter"]
            require(head["studioWorldVersion"] == str(row["version"]) and head["studioFrameId"] == str(row["frame"]),
                    f"{path}: wrong anchor identity")
            require(json.loads(head["studioShutter"]) == sh and head["studioExposureIndex"] == str(sh["exposureIndex"]),
                    f"{path}: wrong exposure metadata on {name}")
            require(int(head["studioShutterTapCount"]) == len(sh["taps"]), f"{path}: tap count")
            for key in ("openSeconds","closeSeconds"):
                field = "studioShutter"+key[0].upper()+key[1:]
                require(np.asarray(head[field]).item() == sh[key], f"{path}: {field}")
            require(("Z" in part.channels) == row["depthMeters"], f"{path}: wrong Z declaration")
            if row["depthMeters"]:
                require(np.asarray(head["studioDepthTimeSeconds"]).item() == row["timeSeconds"],
                        f"{path}: depth is not tagged with anchor time")
        else:
            require("studioShutter" not in head, f"{path}: reference should be an instantaneous render")
        for channel in "RGBA":
            pixels = part.channels[channel].pixels
            require(pixels.shape == (row["height"], row["width"]) and pixels.dtype == np.float16
                    and np.isfinite(pixels).all(), f"{path}: invalid {name}.{channel} half plane")
    return result


def half_code(plane):
    # Signed magnitude -> monotone integer, with -0 and +0 equal.
    bits = plane.view(np.uint16).astype(np.int32)
    return np.where(bits & 0x8000, -(bits & 0x7fff), bits)


def reference_paths(args, row, taps, refs):
    if args.reference_take:
        require(args.anchor is None, "--reference-take already supplies the anchor")
        def match(seconds):
            first = bisect_left(refs, seconds-1.e-8, key=lambda r:r["timeSeconds"])
            last = bisect_right(refs, seconds+1.e-8, key=lambda r:r["timeSeconds"])
            candidates = refs[first:last]
            require(len(candidates) == 1, f"need one instantaneous reference at {seconds:.17g}, got {len(candidates)}")
            return image(args.reference_take, candidates[0])
        return [match(t["seconds"]) for t in taps], match(row["timeSeconds"]) if row["depthMeters"] else None
    require(len(args.samples) == len(taps), f"need {len(taps)} instantaneous EXRs in tap order")
    anchor = args.anchor
    if row["depthMeters"] and not anchor:
        anchor = next((p for p,t in zip(args.samples,taps) if t["seconds"] == row["timeSeconds"]), None)
        require(anchor, "Z needs the instantaneous anchor EXR via --anchor")
    return args.samples, anchor


def check(args, row, refs):
    sh = row["shutter"]
    taps = sh["taps"]
    require(1 <= len(taps) <= 128 and 1 <= row["layers"] <= 2, "bad tap or view count")
    require(math.isfinite(sh["openSeconds"]) and math.isfinite(sh["closeSeconds"])
            and sh["openSeconds"] < sh["closeSeconds"], "invalid shutter interval")
    for i,tap in enumerate(taps):
        require(all(math.isfinite(tap[k]) for k in ("seconds","animationSeconds","weight"))
                and tap["weight"] > 0, f"invalid time or weight at tap {i}")
        if i:
            prev = taps[i-1]
            require(prev["seconds"] < tap["seconds"] and prev["frame"] < tap["frame"]
                    and prev["tick"] <= tap["tick"], f"tap order at {i}")
    total = math.fsum(t["weight"] for t in taps)
    require(abs(total-1.) <= 1.e-6, f"weights sum to {total}")
    reference, anchor = reference_paths(args, row, taps, refs)
    actual = read(image(args.take,row), row, exposure=True)
    # Keep a single running float64 sum for both eyes. All instantaneous
    # files are released after use. No gamma, tone map, clamp or alpha divide.
    accum = np.zeros((row["layers"],4,row["height"],row["width"]),dtype=np.float64)
    for path, tap in zip(reference, taps):
        sample = read(path, row, sample=tap)
        for eye in range(row["layers"]):
            for c, channel in enumerate("RGBA"):
                plane = sample.parts[eye].channels[channel].pixels
                accum[eye,c] += plane.astype(np.float64)*tap["weight"]
        del sample, plane
    anchor_exr = read(anchor, row) if row["depthMeters"] else None
    result = dict(index=row["index"], frame=row["frame"], exposureIndex=sh["exposureIndex"], anchorSeconds=row["timeSeconds"],
                  taps=len(taps), weightSum=total, maxAllowedHalfUlp=args.max_half_ulp,
                  rgbaSamples=int(accum.size), rgbaDifferent=0, rgbaOutsideTolerance=0, maxHalfUlp=0,
                  belowNearest=0, aboveNearest=0, towardZeroDifferent=0,
                  maxAbs=0., depthSamples=0, depthBitMismatches=0, maxDepthAbs=0.)
    signed_error=0.
    for eye, view in enumerate(row["eyes"]):
        part = actual.parts[eye]
        for c, channel in enumerate("RGBA"):
            pixels = part.channels[channel].pixels
            for start in range(0, row["height"], 256):
                ys = slice(start,start+256)
                ref = accum[eye,c,ys]
                rounded = ref.astype(np.float16)
                require(np.isfinite(rounded).all(), "weighted reference outside finite binary16")
                # Diagnose biased image-store conversion even when every error
                # fits in one half step. Compare both directions to the same
                # binary64 reference, including negative and subnormal samples.
                with np.errstate(under="ignore"):
                    toward = np.where(np.abs(rounded) > np.abs(ref),
                                      np.nextafter(rounded,np.float16(0)),rounded)
                result["towardZeroDifferent"] += int(np.count_nonzero(pixels[ys] != toward))
                result["belowNearest"] += int(np.count_nonzero(pixels[ys] < rounded))
                result["aboveNearest"] += int(np.count_nonzero(pixels[ys] > rounded))
                signed_error += float(np.sum(pixels[ys]-ref))
                delta = np.abs(half_code(pixels[ys])-half_code(rounded))
                result["rgbaDifferent"] += int(np.count_nonzero(delta))
                result["rgbaOutsideTolerance"] += int(np.count_nonzero(delta > args.max_half_ulp))
                result["maxAbs"] = max(result["maxAbs"], float(np.max(np.abs(pixels[ys]-ref))))
                maximum = int(delta.max())
                if maximum > result["maxHalfUlp"]:
                    y, x = map(int, np.unravel_index(delta.argmax(), delta.shape))
                    result["maxHalfUlp"] = maximum
                    result["worst"] = dict(eye=view,channel=channel,x=x,y=y+start,
                                           actual=float(pixels[y+start,x]),reference=float(ref[y,x]))
        if anchor_exr is not None:
            z = part.channels["Z"].pixels
            ref = anchor_exr.parts[eye].channels["Z"].pixels
            require(z.shape == ref.shape == (row["height"],row["width"]) and z.dtype == ref.dtype == np.float32
                    and np.isfinite(z).all() and np.isfinite(ref).all(), "invalid anchor depth")
            mismatched = z.view(np.uint32) != ref.view(np.uint32)
            result["depthSamples"] += int(z.size)
            result["depthBitMismatches"] += int(np.count_nonzero(mismatched))
            if mismatched.any() and "depthFirst" not in result:
                y,x = map(int,np.unravel_index(mismatched.argmax(),z.shape))
                result["depthFirst"] = dict(eye=view,x=x,y=y,actual=float(z[y,x]),reference=float(ref[y,x]))
            result["maxDepthAbs"] = max(result["maxDepthAbs"],float(np.max(np.abs(z-ref))))
    result["meanSignedError"] = signed_error/result["rgbaSamples"]
    result["matched"] = not (result["rgbaOutsideTolerance"] or result["depthBitMismatches"])
    return result


def run(args):
    choices = [r for r in records(args.take,args.all) if "shutter" in r
               and (args.frame is None or r["frame"] == args.frame)
               and (args.index is None or r["index"] == args.index)]
    require(choices, "no matching shutter exposure")
    if not args.all:
        require(len(choices)==1, f"select one with --frame or --index, or use --all for {len(choices)} exposures")
    else:
        require(args.reference_take, "--all requires --reference-take")
    refs=[]
    if args.reference_take:
        refs = sorted((r for r in records(args.reference_take) if "shutter" not in r),key=lambda r:r["timeSeconds"])
    if not args.all:
        return check(args, choices[0], refs)
    items=[check(args,r,refs) for r in choices]
    report = dict(count=len(items),matched=all(i["matched"] for i in items),exposures=items)
    for key in ("rgbaSamples","rgbaDifferent","rgbaOutsideTolerance","belowNearest","aboveNearest",
                "towardZeroDifferent","depthSamples","depthBitMismatches"):
        report[key]=sum(i[key] for i in items)
    for key in ("maxHalfUlp","maxAbs","maxDepthAbs"):
        report[key]=max(i[key] for i in items)
    report["meanSignedError"]=math.fsum(i["meanSignedError"]*i["rgbaSamples"] for i in items)/report["rgbaSamples"]
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--take",type=Path,required=True,help="exposure take containing manifest.jsonl")
    chosen = parser.add_mutually_exclusive_group()
    chosen.add_argument("--frame",type=int,help="anchor engine frame")
    chosen.add_argument("--index",type=int,help="submission index in the take")
    chosen.add_argument("--all",action="store_true",help="check all shutter exposures and reject take gaps")
    refs = parser.add_mutually_exclusive_group(required=True)
    refs.add_argument("--samples",type=Path,nargs="+",help="instantaneous EXRs in merged tap order")
    refs.add_argument("--reference-take",type=Path,help="instantaneous take matched by transport time")
    parser.add_argument("--anchor",type=Path,help="instantaneous anchor EXR for Z in --samples mode")
    parser.add_argument("--max-half-ulp",type=int,choices=(0,1),default=1)
    result = run(parser.parse_args())
    print(json.dumps(result,allow_nan=False))
    return int(not result["matched"])


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (ValueError, KeyError, TypeError, IndexError, OverflowError, OSError, RuntimeError) as exc:
        print(f"exposure_check: {exc}",file=sys.stderr)
        sys.exit(2)
