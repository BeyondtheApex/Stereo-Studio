"""Paired cost of the same surface, kernels and scene under two draw commands."""
import argparse
import csv
import json
from pathlib import Path
from performance import digest, distribution
from playback import run, require

WARMUP = 90
FRAMES = 630
MODES = ("indexed_direct", "indexed")


def exercise(player, inputs, destination, rounds):
    programs = {name: inputs / (name+".ir.json") for name in MODES}
    required = ["user_compute_ms", "frame_ms", "gpu_ms", "wait_ms", "prepare_ms", "physics_ms",
                "submit_ms", "animation_ms", "shadow_ms", "surface_ms", "style_ms", "skin_ms"]
    conditions = ["--headless", "--fps", "90", "--rate", "120", "--size", "1920x1080",
                  "--shadow", "1024", "--no-capture", "--prewarm-frames"]
    metadata = dict(player=digest(player), inputs={k: digest(p) for k, p in programs.items()},
                    conditions=conditions, frames=FRAMES, warmup=WARMUP, rounds=rounds, runs=[])
    destination.mkdir(parents=True, exist_ok=False)
    images = {}
    for name, program in programs.items():
        log = run(player, "--program", program, *conditions, "--frames", 12, "--validate",
                  "--shot", destination / (name+".png"))
        (destination / f"{name}.log").write_text(log, encoding="utf8")
        require("Vulkan errors=0 warnings=0" in log, log)
        images[name] = [digest(destination / (name+eye+".png")) for eye in ("", "-right")]
    require(images[MODES[0]] == images[MODES[1]], "Different stereo surfaces")
    metadata["stereo"] = images
    results = {name: {} for name in MODES}
    for i in range(rounds):
        for name in (MODES if i % 2 == 0 else MODES[::-1]):
            prefix = f"{i}-{name}"
            table = destination / (prefix+".csv")
            require(metadata["inputs"][name] == digest(programs[name]), "Program changed")
            log = run(player, "--program", programs[name], *conditions, "--frames", FRAMES,
                      "--warmup", WARMUP, "--metrics", table)
            (destination / (prefix+".log")).write_text(log, encoding="utf8")
            device = next(line for line in log.splitlines() if line.startswith("device="))
            require(device == metadata.setdefault("device", device) and "validation=0" in device, log)
            with table.open(encoding="utf-8-sig", newline="") as src:
                rows = list(csv.DictReader(src))
            rows = [r for r in rows if int(r["frame"]) >= WARMUP]
            require([int(r["frame"]) for r in rows] == list(range(WARMUP, FRAMES)), len(rows))
            require(all(r["valid"] == "1" and int(r["render_readback_bytes"]) == 0 for r in rows),
                    "Unexpected rejection or readback")
            require(all(k in rows[0] for k in required), rows[0])
            report = {}
            for k in required:
                values = [float(r[k]) for r in rows]
                report[k] = distribution(values)
                results[name].setdefault(k, []).extend(values)
            report["over_90hz"] = sum(float(r["frame_ms"]) > 1000/90 for r in rows)
            metadata["runs"].append(dict(id=prefix, csv=digest(table), count=len(rows), durations=report))
        print("pair", i+1, "of", rounds, flush=True)
    metadata["pooled"] = {name: {k: distribution(v) for k, v in series.items()}
                          for name, series in results.items()}
    (destination / "summary.json").write_text(json.dumps(metadata, indent=2)+"\n", encoding="utf8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--player", type=Path, required=True)
    parser.add_argument("--inputs", type=Path, required=True, help="Output from graphics.py")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--rounds", type=int, default=6)
    args = parser.parse_args()
    require(args.rounds >= 2 and args.rounds % 2 == 0, "Use balanced pairs")
    exercise(args.player.resolve(strict=True), args.inputs.resolve(strict=True), args.output.resolve(), args.rounds)
