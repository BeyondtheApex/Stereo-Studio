"""Check every timestamp site across independent slots, including unused multiview query lanes."""
import argparse
import json
import math
from pathlib import Path
import re
import shutil
import subprocess
import sys
from time import monotonic_ns

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "gpu"))
from paired import digest, dump, require, runtime, samples

STAMP = re.compile(r"^gpu_ticks .*? point=(\d+) first=(\d+) last=(\d+) bits=(\d+) period_ns=(\S+)$", re.M)


def run(exe, inputs, output, count, validate):
    output.mkdir(exist_ok=True, parents=True)
    kind = "diagnostic" if validate else "ticks"
    env = runtime("verify" if validate else "time")
    env["STUDIO_SUBMISSION_TRACE"] = "1"
    args = [exe, inputs, "sparse", "direct", kind, output, "15", str(count)]
    with (output / "run.log").open("wb") as log:
        begin = monotonic_ns()
        proc = subprocess.run(args, cwd=output, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=90)
        elapsed = (monotonic_ns() - begin) * 1e-6
    text = (output / "run.log").read_text(encoding="utf8", errors="replace")
    require(proc.returncode == 0 and "validation=" + str(int(validate)) in text,
            "Clock diagnostic failed", args, text[-1200:])
    records = STAMP.findall(text)
    require(len(records) == count + 15, "Incomplete timestamp set")
    rows = samples(output, 15, count)
    result = dict(processMs=elapsed, stamps=len(records), invalid=[], startZero=0)
    for i, (point, a, b, width, period) in enumerate(records):
        require(int(point) == i + 1, "Missing completion receipt", point)
        first, last, bits = map(int, (a, b, width))
        ms = float(period) * ((last - first) & ((1 << bits) - 1)) * 1e-6
        if i >= 15:
            require(math.isclose(ms, rows[i - 15]["gpu_ms"], rel_tol=1e-8, abs_tol=1e-7), "Ticks changed")
        if not first:
            result["startZero"] += 1
        if ms > elapsed or (bits == 64 and first > last):
            result["invalid"].append(dict(index=i, slot=i % 3, first=first, last=last, ms=ms))
    return result


def exercise(exe, inputs, out, views, count=48, baseline=None):
    out.mkdir(exist_ok=True, parents=True)
    report = dict(binary=digest(exe), checks={})
    if baseline:
        report["reference"] = digest(baseline)
    for mask in (0, 1, 3, 5, 7, 15, 63):
        layers = max(1, mask.bit_length())
        if layers > views:
            continue
        target = out / str(mask)
        programs = target / "inputs"
        programs.mkdir(exist_ok=True, parents=True)
        shutil.copytree(inputs / ".studio", programs / ".studio", dirs_exist_ok=True)
        shutil.copy2(inputs / "LargeWorld.ir.json", programs)
        plan = json.loads((inputs / "LargeDirect.ir.json").read_bytes())
        draw = plan["steps"][-1]
        draw["mask"] = mask
        attachment = draw["colors"][0]["view"]
        plan["resources"][attachment["index"]]["layers"] = attachment["count"] = layers
        # Keep the first layer observable even when others are sparse.
        plan["outputs"][-1]["view"]["count"] = 1
        dump(programs / "LargeDirect.ir.json", plan)
        group = report["checks"][str(mask)] = {}
        if baseline:
            group["prior"] = run(baseline, programs, target / "prior", count, False)
            group["current"] = run(exe, programs, target / "current", count, False)
        group["validation"] = run(exe, programs, target / "validation", min(48, count), True)
        dump(out / "results.json", report)
        print("Timestamp mask", mask, {k: len(v["invalid"]) for k, v in group.items()}, flush=True)
        require(all(not x["invalid"] for k, x in group.items() if k != "prior"), "Impossible GPU interval", mask)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    for arg in ("exe", "inputs", "out", "baseline"):
        ap.add_argument("--" + arg, type=Path, required=True)
    ap.add_argument("--frames", type=int, default=4096)
    a = ap.parse_args()
    root = a.inputs.resolve()
    device = json.loads((root.parent / "verification.json").read_bytes())["reload"]["device"]
    limit = int(re.search(r"multiview=(\d+)", device).group(1))
    exercise(a.exe.resolve(), root, a.out.resolve(), limit, a.frames, a.baseline.resolve())
