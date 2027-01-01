"""Interleaved offscreen performance, separate optional graph diagnostics."""
from __future__ import annotations

import argparse
import csv
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
import time
from pathlib import Path
from types import SimpleNamespace

import compare

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import bench
import workloads as wl

require = wl.require


def binaries(path):
    files = [path, *path.parent.glob("*.dll"), *wl.deployed_shaders(path.parent)]
    return {f.relative_to(path.parent).as_posix(): wl.sha(f) for f in files}


def run(args, manifest, case, rep, *, batches=1):
    conf = manifest["settings"]
    item = manifest["cases"][case]
    name = f"{case}-{rep:02d}"
    path = args.out / (name + ".csv")
    player = args.player
    cmd = [player, "--program", args.set / item["path"], "--headless",
           "--size", conf["size"], "--fps", str(conf["fps"]), "--rate", str(conf["rate"]),
           "--workers", "0", "--warmup", str(conf["warmup"]), "--frames", str(item["frames"]),
           "--prewarm", "--prewarm-frames", "--no-capture", *item["flags"], "--metrics", path]
    env = os.environ.copy()
    env.pop("STUDIO_GPU_TRACE", None)
    if args.trace:
        env["STUDIO_GPU_TRACE"] = "1"
    started = time.perf_counter()
    child = subprocess.run(cmd, env=env, cwd=ROOT, capture_output=True, encoding="utf8",
                           errors="replace", timeout=150)
    elapsed = time.perf_counter() - started
    output = child.stdout + child.stderr
    (args.out / (name + ".log")).write_text(output, encoding="utf8")
    require(not child.returncode and "Vulkan errors=0 warnings=0" in output, f"player failure {name}")
    require(f"raster_samples={item['samples']} " in output, f"sample count {name}")
    info = [s for s in output.splitlines() if s.startswith(("device=", "raster_samples=", "avatar_vertices="))]
    require(len(info) == 2 + batches and "validation=0" in info[0], f"missing environment {name}")
    stats, states = bench.stats(path, conf["warmup"], conf["fps"], conf["rate"])
    require(len(states) == item["frames"] and not stats["readback"], f"unexpected frames or readback {name}")
    with path.open(encoding="utf8", newline="") as stream:
        reader = csv.DictReader(stream)
        fields = [k for k in reader.fieldnames if not k.endswith("_ms") and k != "frame_start_ns"]
        stable = wl.identity([fields, [[row[k] for k in fields] for row in reader]])
    stats.update(run=rep, command=list(map(str, cmd)), hardware=info,
                 memory=[s for s in output.splitlines() if s.startswith(("vma ", "physics_memory "))],
                 state=stable, elapsed_s=elapsed)
    traces = [dict(re.findall(r"(\w+)=([\d.]+)", row))
              for row in output.splitlines() if row.startswith("gpu_schedule ")]
    if args.trace:
        measured = [r for r in traces if r["prime"] == "0"][conf["warmup"]:]
        require(len(measured) == stats["count"], "missing graph samples")
        stats["schedule"] = {k: bench.distribution([float(r[k]) for r in measured]) for k in
                             ("prepare_us", "record_us", "tasks", "resources", "batches", "buffers", "images")}
        stats["schedule"]["plans"] = {k:int(measured[-1][k]) for k in ("builds", "hits", "plans")}
    else:
        require(not traces, "unrequested graph diagnostics")
    print(name, stats["count"], "P95", stats["timings"]["frame_ms"]["p95"], "misses", stats["missed"],
          "wall", round(elapsed, 2), flush=True)
    return stats


MODES = ("default", "native", "extra")


def prepare(args, manifest):
    """Preserve all relative asset, shader and sibling paths in private, unmodified source copies."""
    configs = {}
    for variant in MODES:
        dest = args.out / variant
        folder = dest / "inputs"
        shutil.copytree(args.set, folder)
        config = SimpleNamespace(player=args.player, out=dest, set=folder, trace=args.trace,
                                 frames=args.verify, size=manifest["settings"]["size"])
        configs[variant] = config
        if variant == "default":
            continue
        typed = json.loads((args.plans / (variant + ".ir.json")).read_text(encoding="utf8"))
        for name in args.cases:
            file = folder / manifest["cases"][name]["path"]
            program = json.loads(file.read_text(encoding="utf8"))
            require(program.pop("views") == ["left", "right"] and "outputs" not in program,
                    "reference must use native implicit stereo")
            program["outputs"] = typed["outputs"]
            file.write_text(json.dumps(program, ensure_ascii=False, indent=2) + "\n", encoding="utf8")
    return configs


def physics(path):
    with path.open(encoding="utf8", newline="") as stream:
        rows = csv.DictReader(stream)
        keys = [k for k in rows.fieldnames if not k.endswith("_ms") and
                k not in ("frame_start_ns", "render_upload_bytes", "draws", "filter_draws")]
        return wl.identity([keys, [[r[k] for k in keys] for r in rows]])


def trace(config, name, warmup, count, variant):
    lines = (config.out / (name + ".log")).read_text(encoding="utf8").splitlines()
    def data(prefix):
        return [dict((k, int(v)) for k, v in re.findall(r"(\w+)=(\d+)", line))
                for line in lines if line.startswith(prefix + " ")]
    batches = 2 if variant == "extra" else 1
    rows = data("gpu_outputs")[warmup:]
    require(len(rows) == count and all(r["batches"] == batches and r["views"] == batches + 1 and
            r["aliases"] == (0 if variant == "default" else batches) and r["submissions"] == 1 and
            not (r["copies"] or r["blits"] or r["read_bytes"]) for r in rows),
            f"non-native output path {variant}/{name}")
    return dict(images=data("gpu_view_memory"), maxima={k:max(r[k] for r in rows)
                for k in rows[0] if k != "frame"})


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for field in ("set", "player", "plans", "out"):
        p.add_argument("--" + field, required=True, type=lambda s: Path(s).resolve())
    p.add_argument("--cases", nargs="+", default=["rigid", "mixed", "cast", "directed"])
    p.add_argument("--repeat", type=int, default=4)
    p.add_argument("--verify", type=int, default=0, help="compare this many stereo PNG pairs instead of timing")
    p.add_argument("--trace", action="store_true")
    p.add_argument("--enforce", action="store_true", help="apply frame budget to both equivalent stereo workloads")
    args = p.parse_args()
    require(not args.out.exists() and not args.out.is_relative_to(args.set), "provide a fresh output directory")
    require(0 < args.repeat <= 50 and 0 <= args.verify <= 120, "bad count")
    require(not (args.enforce and (args.trace or args.verify)), "diagnostics are separate")
    require(not (args.trace and args.verify), "pixel checks and graph diagnostics are separate")
    manifest = wl.validate(args.set)
    require(set(args.cases).issubset(manifest["cases"]), "unknown workload")
    configs = prepare(args, manifest)
    report = dict(executable=binaries(args.player), input=wl.identity(manifest),
                  settings=manifest["settings"], trace=args.trace, verify=args.verify, cases={})
    for case in args.cases:
        desc = manifest["cases"][case]
        names = {k:wl.sha(v.set / desc["path"]) for k, v in configs.items()}
        group = report["cases"][case] = dict(inputs=names, runs=[])
        scene_hash = stable = first_files = hardware = None
        for i in range(1 if args.verify else args.repeat):
            for variant in MODES if not i % 2 else MODES[::-1]:
                config = configs[variant]
                batches = 2 if variant == "extra" else 1
                if args.verify:
                    source = (config.set / desc["path"], desc["flags"])
                    result = compare.execute(config, case, source=source, batches=batches, workload=manifest['settings'])
                    path = config.out / case / "player" / "frame.csv"
                    stable_state = result["files"]["counters"]
                    selected = {k:v for k,v in result["files"].items() if k not in ("source", "device", "counters")}
                    if first_files is None:
                        first_files = selected
                    require(selected == first_files, "stereo pixel, pose, event or actor mismatch " + case + "/" + variant)
                else:
                    result = run(config, manifest, case, i, batches=batches)
                    name = f"{case}-{i:02d}"
                    path = config.out / (name + ".csv")
                    stable_state = result["state"]
                    device = result["hardware"][0]
                    hardware = device if hardware is None else hardware
                    require(hardware == device, "device changed")
                    if args.trace:
                        result["outputs"] = trace(config, name, manifest["settings"]["warmup"], result["count"], variant)
                if variant != "extra":
                    stable = stable_state if stable is None else stable
                    require(stable == stable_state, "equivalent view counters changed")
                result["physics"] = physics(path)
                scene_hash = result["physics"] if scene_hash is None else scene_hash
                require(scene_hash == result["physics"], "world state changed")
                result["variant"] = variant
                group["runs"].append(result)
                (args.out / "results.json").write_text(json.dumps(report, indent=2), encoding="utf8")
        require(all(wl.sha(v.set / desc["path"]) == names[k] for k,v in configs.items()), "private inputs changed")
        if not args.verify:
            timings = {k:[r["timings"]["frame_ms"]["p95"] for r in group["runs"]
                         if r["variant"] == k] for k in MODES}
            group["medianP95"] = {k:statistics.median(xs) for k,xs in timings.items()}
            group["pairedP95delta"] = {k:statistics.median(x-y for x,y in zip(xs, timings["default"]))
                                       for k,xs in timings.items() if k != "default"}
            print(case, group["medianP95"], group["pairedP95delta"], flush=True)
    require(binaries(args.player) == report["executable"], "binary changed during test")
    require(wl.identity(wl.validate(args.set)) == report["input"], "original workloads changed")
    (args.out / "results.json").write_text(json.dumps(report, indent=2), encoding="utf8")
    if args.enforce:
        require(all(g["medianP95"][k] < report["settings"]["budgetMs"]
                    for g in report["cases"].values() for k in ("default", "native")), "stereo timing over budget")


if __name__ == "__main__":
    main()
