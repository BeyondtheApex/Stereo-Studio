"""Compare bindings, batched drawing and mesh shading in one graph."""
import argparse
import json
from pathlib import Path
import re
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from paired import calls, compare, digest, dump, execute, quantiles, require, samples, schedule

MODES = ("fixed", "table", "batch", "mesh", "layer")
GRIDS = (8, 64)
PAIRS = (("fixed", "table"), ("table", "batch"), ("batch", "mesh"), ("batch", "layer"))
CASES = [(f"{grid}-{candidate}", baseline, candidate)
         for grid in GRIDS for baseline, candidate in PAIRS]
FIELDS = ("frame_ms", "prepare_ms", "record_ms", "submit_ms", "wait_ms")


def settings(text, label):
    line, = [s for s in text.splitlines() if s.startswith(label + " ")]
    return dict(token.split("=", 1) for token in line.split()[1:])


def launch(exe, folder, mode, kind, grid, warm, frames):
    log = execute([exe, mode, kind, folder, str(grid), str(warm), str(frames)], folder, kind)
    if log is None:
        return None
    return read_stage(log, folder, mode, kind, grid, warm, frames)


def read_stage(log, folder, mode, kind, grid, warm, frames):
    require("validation=" + str(int(kind == "verify")) in log, "Wrong diagnostic mode", folder)
    device, = [s for s in log.splitlines() if s.startswith("device=")]
    config = settings(log, "work")
    features = settings(log, "features")
    expected = {"mode": mode, "pass": kind, "cells": grid * grid, "pixels": 512 * 512,
                "materials": 32, "mesh": int(mode == "mesh"), "indexing": int(mode not in ("fixed", "layer")),
                "upload": 128, "readback": (warm + frames) * 512 * 512 * 4 if kind == "verify" else 0,
                "warmup": warm, "frames": frames}
    require(all(config[k] == str(v) for k, v in expected.items()), "Geometry workload changed", config)
    result = dict(device=re.sub(r" validation=[01]", "", device), config=config, features=features)
    rows = samples(folder, warm, frames)
    require(all((r["gpu_ms"] >= 0) == (kind == "ticks") for r in rows), "Mixed diagnostics", folder)
    if kind == "verify":
        image = folder / "pixels.bin"
        require(image.stat().st_size == expected["readback"], "Unexpected verification byte count")
        result["pixels"] = digest(image)
    if kind == "api":
        n = warm + frames
        visits = n * grid * grid
        expected = dict(vkQueueSubmit2=n, vkCreateGraphicsPipelines=1, vkUpdateDescriptorSets=1,
                        vkCmdBeginRendering=n, vkCmdEndRendering=n, vkCmdCopyBufferToImage=1,
                        vkCmdCopyImageToBuffer=0, vkCmdBindDescriptorSets=visits if mode == "fixed" else n,
                        vkCmdDraw=visits if mode in ("fixed", "table") else 0 if mode == "mesh" else n,
                        vkCmdDrawMeshTasksEXT=n if mode == "mesh" else 0)
        measured = calls(folder)
        require(all(measured[k] == v for k, v in expected.items()), "Unexpected geometry commands", folder,
                {k: [v, measured[k]] for k, v in expected.items() if measured[k] != v})
        result["calls"] = dict(measured)
    if kind in ("time", "ticks"):
        result["metrics"] = quantiles(rows, FIELDS if kind == "time" else ("gpu_ms",))
        result["table"] = digest(folder / "samples.csv")
    return result


def verified(exe, out):
    doc = json.loads((out / "verification.json").read_bytes())
    require(doc["binary"] == digest(exe), "Geometry executable changed")
    for kind in ("verify", "api"):
        require(len(doc[kind]) == len(GRIDS) * len(MODES), "Missing geometry cases", kind)
        for grid in GRIDS:
            for mode in MODES:
                label = f"{grid}-{mode}"
                folder = out / kind / label
                text = (folder / "run.log").read_text(encoding="utf8", errors="replace")
                require(read_stage(text, folder, mode, kind, grid, 0, 3) == doc[kind][label],
                        "Geometry evidence changed", folder)
    for grid in GRIDS:
        require(len({doc["verify"][f"{grid}-{m}"]["pixels"] for m in MODES}) == 1, "Images differ")
    return doc


def summarize(out):
    doc = json.loads((out / "measurements.json").read_text(encoding="utf8"))
    runs = doc["runs"]
    order = list(schedule(CASES, doc["pairs"]))
    require(len(order) == len(runs), "Missing process")
    for (label, turn, role, mode), run in zip(order, runs):
        require((label, turn, role, mode) == (run["case"], run["turn"], run["role"], run["config"]["mode"]),
                "Incorrect measurement order")
        require(int(run["config"]["cells"]) == int(label.split("-")[0]) ** 2, "Wrong grid")
    for run in [*runs, *doc["ticks"].values()]:
        folder = out / run["folder"]
        fields = FIELDS if run["config"]["pass"] == "time" else ("gpu_ms",)
        require(digest(folder / "samples.csv") == run["table"] and
                quantiles(samples(folder, doc["warmup"], doc["frames"]), fields) == run["metrics"],
                "Corrupt samples", folder)
    result = dict(processes=len(runs), frames=len(runs) * doc["frames"], comparisons=compare(runs, FIELDS),
                  gpu={name: r["metrics"]["gpu_ms"] for name, r in doc["ticks"].items()})
    dump(out / "summary.json", result)
    for name, statistics in result["comparisons"].items():
        print(name, "P95", statistics["frame_ms_p95"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--exe", type=Path)
    parser.add_argument("--pairs", type=int, default=12)
    parser.add_argument("--warmup", type=int, default=30)
    parser.add_argument("--frames", type=int, default=90)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--api", action="store_true")
    modes.add_argument("--measure", action="store_true")
    modes.add_argument("--summarize", action="store_true")
    args = parser.parse_args()
    out = args.out.resolve()
    if args.summarize:
        summarize(out)
        return
    require(args.exe, "Expected --exe")
    exe = args.exe.resolve(strict=True)
    require(not args.measure or not out.exists() or not any(out.iterdir()), "Choose a new directory")
    out.mkdir(exist_ok=True, parents=True)
    doc = dict(binary=digest(exe), verify={}, api={}, ticks={}, runs=[],
               pairs=args.pairs, warmup=args.warmup, frames=args.frames)
    device = None
    for grid in GRIDS:
        group = {}
        for mode in MODES:
            label = f"{grid}-{mode}"
            r = launch(exe, out / "verify" / label, mode, "verify", grid, 0, 3)
            if r is None:
                print("Unavailable", label, flush=True)
                continue
            if device is None:
                device = r["device"]
            require(r["device"] == device, "Device changed")
            doc["verify"][label] = r
            group[mode] = r["pixels"]
        require("fixed" in group and "layer" in group and len(set(group.values())) == 1,
                "Images differ", group)
        print("Verified", grid * grid, "cells", list(group), group["fixed"], flush=True)
    dump(out / "verification.json", doc)
    if len(doc["verify"]) != len(GRIDS) * len(MODES):
        sys.exit(77)
    if args.api or args.measure:
        for grid in GRIDS:
            for mode in MODES:
                label = f"{grid}-{mode}"
                r = launch(exe, out / "api" / label, mode, "api", grid, 0, 3)
                require(r and r["device"] == device, "Device changed in API dump")
                doc["api"][label] = r
                print("API", label, "bindings", r["calls"]["vkCmdBindDescriptorSets"], flush=True)
        dump(out / "verification.json", doc)
    if not args.measure:
        return
    require(args.pairs > 0 and args.pairs % 6 == 0 and args.warmup > 0 and args.frames >= 20,
            "Invalid measurement schedule")
    for grid in GRIDS:
        for mode in MODES:
            label = f"{grid}-{mode}"
            folder = out / "ticks" / label
            r = launch(exe, folder, mode, "ticks", grid, args.warmup, args.frames)
            require(r and r["device"] == device, "Missing device timing")
            doc["ticks"][label] = dict(r, folder=str(folder.relative_to(out)))
    for i, (label, turn, role, mode) in enumerate(schedule(CASES, args.pairs)):
        folder = out / "time" / f"{i:03}-{label}-{turn:02}-{role}"
        r = launch(exe, folder, mode, "time", int(label.split("-")[0]), args.warmup, args.frames)
        require(r and r["device"] == device, "Device changed in timing")
        doc["runs"].append(dict(r, case=label, turn=turn, role=role, folder=str(folder.relative_to(out))))
        if i % 12 == 11:
            print("Measured", i + 1, "processes", flush=True)
    require(digest(exe) == doc["binary"], "Binary changed during measurement")
    dump(out / "measurements.json", doc)
    summarize(out)


if __name__ == "__main__":
    main()
