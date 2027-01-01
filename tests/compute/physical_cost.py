"""GPU publication to procedural draw. Hold display and step rates fixed."""
import argparse
import csv
import json
import os
from pathlib import Path
import re

from playback import run, require
from performance import digest, distribution

CONDITIONS = ["--headless", "--size", "1920x1080", "--shadow", "1024", "--fps", "90",
              "--rate", "120", "--workers", "4", "--parallel-frame", "--no-capture",
              "--interpolate-physics", "--prewarm-frames"]
MODES = {"normal": [], "pipeline": ["--pipeline-simulation"]}
VISIBILITY = {"padded": [], "compact": []}
FRAMES, WARMUP = 360, 45
FIELDS = ("frame_ms", "wait_ms", "prepare_ms", "submit_ms", "physics_ms", "animation_ms",
          "gpu_ms", "user_compute_ms", "shadow_ms", "surface_ms")
COUNTS = (1, 65, 1025)


def play(player, spec, switches, directory, prefix, check=False):
    table = directory / (prefix+".csv")
    count = 11 if check else FRAMES
    flags = ["--validate", "--shot", directory / (prefix+".png")] if check else ["--warmup", WARMUP]
    env = os.environ.copy()
    env.pop("STUDIO_GPU_TRACE", None)
    if check:
        env["STUDIO_GPU_TRACE"] = "1"
    trace = run(player, "--program", spec, *CONDITIONS, *switches, "--metrics", table,
                "--frames", count, *flags, env=env)
    (directory / (prefix+".log")).write_text(trace, encoding="utf8")
    with table.open(encoding="utf-8-sig", newline="") as f:
        rows = list(csv.DictReader(f))
    require([int(r["frame"]) for r in rows] == list(range(count)), "Frame sequence")
    require("publication=device" in trace and "Vulkan errors=0 warnings=0" in trace, trace)
    require(all(int(r["host_steps"]) == 0 and int(r["presented"]) == 1 and
                not int(r["target_pose_reads"]) for r in rows), "Host access or incomplete frame")
    if check:
        records = re.findall(r"gpu_geometry frame=(\d+) uploads=(\d+) peak_bytes=(\d+) readback_bytes=(\d+)", trace)
        require(len(records)==count and all(int(r[1])==int(r[3])==0 for r in records),
                "Unexpected transfer across the compute boundary")
        require(trace.count("submissions=1 draws=") == count, "Extra rendering submissions")
        require("validation=1" in trace, "Verification needs validation layers")
        return dict(images=[digest(directory / (prefix+suffix+".png")) for suffix in ("", "-right")],
                    geometry_peak=max(int(r[2]) for r in records))
    device = next(line for line in trace.splitlines() if line.startswith("device="))
    require("validation=0" in device, device)
    require(not any(int(r["render_readback_bytes"]) for r in rows), "Timed frame readback")
    require(sum(int(r["device_steps"]) for r in rows)>0, "Inactive physics")
    return rows[WARMUP:], device, digest(table)


def programs(inputs, n, modes):
    if modes == MODES:
        return {mode: inputs / f"rigid_{n}_{n}.ir.json" for mode in modes}
    files = {mode: inputs / f"{mode}_{n}_{n}.ir.json" for mode in modes}
    a, b = [json.loads(files[mode].read_bytes()) for mode in ("padded", "compact")]
    pack = a["compute"]["steps"][-1]
    require(pack["name"] == "pack" and pack["params"] == [n, 1], "Expected padded mesh")
    pack["params"][1] = 0
    require(a == b, "Only the GPU count select word can change")
    return files


def prepare(player, inputs, output, modes=MODES):
    output.mkdir(parents=True, exist_ok=False)
    report = dict(player=digest(player), conditions=CONDITIONS, modes=modes, cases={})
    for n in COUNTS:
        specs = programs(inputs, n, modes)
        results = [play(player, specs[mode], switches, output, f"check-{n}-{mode}", True)
                   for mode, switches in modes.items()]
        require(results[0]["images"] == results[1]["images"], f"Stereo mismatch at {n}")
        if modes == VISIBILITY:
            require(results[0]["geometry_peak"] == results[1]["geometry_peak"], "Different allocation sizes")
        report["cases"][str(n)] = dict(results=results, programs={k:digest(f) for k,f in specs.items()})
        print("verified", n, flush=True)
    (output / "checks.json").write_text(json.dumps(report, indent=2)+"\n", encoding="utf8")


def measure(player, inputs, output, label, rounds, modes=MODES):
    check = json.loads((output / "checks.json").read_bytes())
    require(check["player"]==digest(player) and check["conditions"]==CONDITIONS and
            check["modes"]==modes, "Changed conditions")
    directory = output / label
    directory.mkdir(exist_ok=False)
    report = dict(checks=check, rounds=rounds, frames=FRAMES, warmup=WARMUP, runs=[], pooled={})
    for n in COUNTS:
        specs = programs(inputs, n, modes)
        trial = check["cases"][str(n)]
        sample = {mode: {k: [] for k in FIELDS} for mode in modes}
        for i in range(rounds):
            for mode in (list(modes) if i%2==0 else list(reversed(modes))):
                spec = specs[mode]
                # Legacy frozen checks used one digest for both scheduling modes.
                key_sha = trial["programs"][mode] if "programs" in trial else trial["program"]
                require(key_sha==digest(spec), "Changed program")
                key = f"{n}-{i}-{mode}"
                rows, device, sha = play(player, spec, modes[mode], directory, key)
                require(report.setdefault("device", device)==device, "Device changed")
                times = {k: [float(row[k]) for row in rows] for k in FIELDS}
                for k, v in times.items():
                    sample[mode][k].extend(v)
                report["runs"].append(dict(id=key, csv=sha, samples=len(rows),
                    durations={k:distribution(v) for k, v in times.items()},
                    over_90hz=sum(v>1000/90 for v in times["frame_ms"]),
                    uploads=sum(int(r["render_upload_bytes"]) for r in rows),
                    steps=sum(int(r["device_steps"]) for r in rows)))
        for mode in modes:
            pooled = {k:distribution(v) for k, v in sample[mode].items()}
            report["pooled"][f"{n}-{mode}"] = pooled
            print(n, mode, pooled["frame_ms"], flush=True)
    (directory / "summary.json").write_text(json.dumps(report, indent=2)+"\n", encoding="utf8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--player", type=Path, required=True)
    parser.add_argument("--inputs", type=Path, required=True, help="Output from physical.py")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--prepare", action="store_true")
    parser.add_argument("--visibility", action="store_true",
                        help="Compare a padded GPU command count to the exact visible count")
    parser.add_argument("--rounds", type=int, default=4)
    parser.add_argument("--label", default="balanced")
    args = parser.parse_args()
    require(args.rounds >= 2 and args.rounds % 2 == 0, "Use balanced pairs")
    require(args.label.isidentifier(), "Invalid label")
    params = (args.player.resolve(strict=True), args.inputs.resolve(strict=True), args.output.resolve())
    modes = VISIBILITY if args.visibility else MODES
    if args.prepare:
        prepare(*params, modes)
    else:
        measure(*params, args.label, args.rounds, modes)
