"""Fixed, matched retarget cost. Pass a fresh output directory and the same build as retarget.py."""
import argparse
import csv
import json
import math
import os
from pathlib import Path
import re
import shutil
import statistics
import subprocess

from records import require, digest
from retarget import ROOT, compile_ir

COLD = 45
N = 390
ORDER = ("ABC", "CBA", "ACB", "BCA", "BAC", "CAB")
FIELDS = ("frame_ms", "prepare_ms", "submit_ms", "wait_ms", "gpu_ms", "skin_ms",
          "user_compute_ms", "surface_ms", "main_cycles", "process_cycles", "render_upload_bytes")
ENV = {k: v for k, v in os.environ.items() if k not in {"STUDIO_GPU_TRACE", "STUDIO_SUBMISSION_TRACE", "VK_LAYER_VALIDATE_SYNC"}}


def project(args, root, mode):
    launch = dict(device=dict(headless=True), tasks=dict(workers=2, prewarm=True, prewarmFrames=True),
                  playback=dict(frames=N, warmup=COLD), clock=dict(displayHz=90, physicsHz=120),
                  scene=dict(size=dict(width=1920, height=1080), shadow=1024), capture=dict(disabled=True),
                  diagnostics=dict(profile=True, metrics="frames.csv"))
    entry = root/(mode+".ts")
    entry.write_text("import type {Project} from 'studio/launcher'\nexport default "+json.dumps(dict(
        program=mode+".ir.json", modules=["joints.dll"], launch=launch))+" satisfies Project\n")
    for audit in (True, False):
        folder = root/(mode+"-audit" if audit else mode)
        flags = ["--set", "--sequence=layers", "--set", "--every=90"] if audit else []
        subprocess.run([args.node, ROOT/"tools/launcher/launch.mjs", entry, "--bin", args.host.parent,
                        "--out", folder, "--prepare", *flags], env=ENV, stdout=subprocess.DEVNULL,
                       timeout=60, check=True)


def execute(args, root, mode, label):
    folder = root/mode
    with (root/(label+".log")).open("wb") as log:
        subprocess.run([args.host, folder/"launch.json"], cwd=root, env=ENV, stdout=log,
                       stderr=subprocess.STDOUT, timeout=60, check=True)
    (folder/"frames.csv").rename(root/(label+".csv"))


def audit(root):
    def views(name):
        folder = root/(name+"-audit")/"layers"
        return {p.name: digest(p) for p in folder.glob("*.png") if int(p.name[1:7]) >= COLD}
    a, b = views("reference"), views("track")
    require(a == b and len(a) >= 8, (a, b))
    return a


def percentile(values, p):
    return sorted(values)[math.ceil(p*len(values))-1]


def report(root):
    result = dict(views=audit(root), samples={}, comparisons={})
    if (root/"subject.json").is_file():
        result["subject"] = json.loads((root/"subject.json").read_bytes())
        for relative, expected in result["subject"]["assets"].items():
            require(digest(root/relative) == expected, relative)
    times = None
    uploads = None
    for i, order in enumerate(ORDER):
        for letter in order:
            label = letter+str(i)
            log = (root/(label+".log")).read_text(encoding="utf8", errors="replace")
            require("Vulkan errors=0 warnings=0" in log and "validation=0" in log and
                    f"rendered={N} presented={N}" in log and "start extent=1920x1080x2 shadow=1024 rate=120" in log,
                    label)
            host = next(line for line in log.splitlines() if line.startswith("host_interval "))
            cycles = dict((k, int(v)) for k, v in re.findall(r"(\w+)=(\d+)", host))
            with (root/(label+".csv")).open(encoding="utf-8-sig") as f:
                raw = list(csv.DictReader(f))
            require(len(raw) == N and all(int(row["frame"]) == j for j,row in enumerate(raw)), label)
            rows = raw[COLD:]
            seq = [[r[k] for k in ("frame", "tick", "time_s", "animation_s", "version", "actors", "draws")] for r in rows]
            if result.get("subject", {}).get("world"):
                require("physics=direct " in log and all(int(r["tick"]) == int(r["frame"])*120//90 and
                        int(r["host_steps"]) == 0 for r in rows) and
                        any(int(r["sim_blend_output_bytes"]) for r in rows), "Physics input mismatch")
            data = [int(r["render_upload_bytes"]) for r in rows]
            if times is None:
                times, uploads = seq, data
            require(all(x-y == (73*36 if letter == "C" else 0) for x,y in zip(data, uploads)), label)
            require(len(rows) == N-COLD == cycles["frames"] and times == seq and
                    all(int(r["frame"]) >= COLD and int(r["actors"]) == 2 and int(r["presented"]) and
                        not int(r["render_readback_bytes"]) for r in rows), (label, len(rows), cycles))
            run = dict(csv=digest(root/(label+".csv")), log=digest(root/(label+".log")))
            for key in FIELDS:
                run[key] = (cycles[key]/len(rows) if key in cycles else percentile([float(r[key]) for r in rows], .95))
            run["p99"] = percentile([float(r["frame_ms"]) for r in rows], .99)
            run["reserve"] = sum(float(r["frame_ms"]) > .7*1000/90 for r in rows)
            run["late"] = sum(float(r["frame_ms"]) > 1000/90 for r in rows)
            result["samples"][label] = run
    for key in (*FIELDS, "p99", "reserve", "late"):
        a, b, c = [[result["samples"][letter+str(i)][key] for i in range(len(ORDER))] for letter in "ABC"]
        paired = [z-(x+y)/2 for x,y,z in zip(a,b,c)]
        result["comparisons"][key] = dict(A=statistics.median(a), B=statistics.median(b), C=statistics.median(c),
             delta=statistics.median(paired), repeat=max(abs(x-y) for x,y in zip(a,b)))
        print(key, *(round(n, 6) for n in result["comparisons"][key].values()))
    result["totals"] = {k:sum(r[k] for r in result["samples"].values()) for k in ("reserve", "late")}
    print("late/reserve", result["totals"])
    (root/"results.json").write_text(json.dumps(result, indent=2), encoding="utf8")


def measure(args, root):
    root.mkdir(exist_ok=False)
    shutil.copy2(args.module, root/"joints.dll")
    for m in ("reference", "track"):
        if args.built:
            shutil.copy2(args.built/(m+".ir.json"), root/(m+".ir.json"))
        else:
            compile_ir(args, root, m)
    if args.built:
        shutil.copytree(args.built/".studio", root/".studio")
    for m in ("reference", "track"):
        project(args, root, m)
        execute(args, root, m+"-audit", m+"-check")
    files = [root/"joints.dll", root/"track.ir.json", root/"reference.ir.json"]
    for kind in ("track", "reference"):
        files.append(root/kind/"launch.json")
        plan = json.loads((root/(kind+".ir.json")).read_bytes())["compute"]
        files.extend(root/".studio"/"compute"/(k["module"]+".spv") for k in plan["steps"] if k["op"] == "kernel")
    snapshot = dict(host=digest(args.host), assets={p.relative_to(root).as_posix(): digest(p) for p in files},
                    order=ORDER, frames=N, warmup=COLD, world=args.world)
    (root/"subject.json").write_text(json.dumps(snapshot, indent=2), encoding="utf8")
    print("verified", len(audit(root)), "eyes")
    for i, order in enumerate(ORDER):
        for letter in order:
            print(letter+str(i), flush=True)
            execute(args, root, "track" if letter == "C" else "reference", letter+str(i))
    require(digest(args.host) == snapshot["host"], "Player changed during timing")
    report(root)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("output", type=Path)
    for key in ("check", "host", "node", "module", "built"):
        parser.add_argument("--"+key, type=Path)
    parser.add_argument("--report", action="store_true")
    parser.add_argument("--world", action="store_true", help="Add GPU-driven rigid geometry and a second view group")
    opts = parser.parse_args()
    if opts.report:
        report(opts.output)
    else:
        measure(opts, opts.output.resolve())
