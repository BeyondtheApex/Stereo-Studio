"""Run two frozen native hosts on the same baked route, with optional NVIDIA telemetry."""
import argparse
from contextlib import contextmanager
import csv
import datetime
import json
from pathlib import Path
import re
from statistics import median
import subprocess

import numpy as np

from bake import digest
from metrics import BUDGETS, read_json, rows
from run import render


FIELDS = ("timestamp", "clocks.current.graphics", "clocks.current.memory", "utilization.gpu",
          "power.draw", "temperature.gpu", "memory.used", "clocks_event_reasons.gpu_idle")
COUNTERS = ("sw_power_cap", "sw_thermal_slowdown", "hw_thermal_slowdown", "hw_power_brake_slowdown")
METRICS = ("submitMs", "waitMs", "gpuMs", "intervalMs")


@contextmanager
def telemetry(exe, path, gpu):
    if not exe:
        yield
        return
    fields = [*FIELDS, *("clocks_event_reasons_counters." + key for key in COUNTERS)]
    with path.open("x") as stream:
        process = subprocess.Popen([exe, "-i", gpu, "--query-gpu=" + ",".join(fields),
                                    "--format=csv,nounits,noheader", "-lms", "200"], stdout=stream)
        try:
            yield
            if process.poll() is not None:
                raise RuntimeError(f"Telemetry stopped early ({process.returncode})")
        finally:
            if process.poll() is None:
                process.terminate()
            process.wait()


def samples(path):
    with path.open(newline="") as f:
        for row in csv.reader(f, skipinitialspace=True):
            if len(row) != len(FIELDS) + len(COUNTERS):
                continue  # A terminated recorder can leave an incomplete final row.
            timestamp = datetime.datetime.strptime(row[0], "%Y/%m/%d %H:%M:%S.%f").timestamp()
            def number(v):
                try:
                    value = float(v)
                    return value if np.isfinite(value) else None
                except ValueError:
                    return None
            yield round(timestamp * 1e9), [number(x) for x in row[1:]]


def sensors(trace, clock):
    series = [(t, v) for t, v in trace if clock["utcStartNs"] <= t <= clock["utcEndNs"]]
    if len(series) < 2:
        raise ValueError("Too few device samples for this process")
    us = (series[-1][0] - series[0][0]) / 1000.
    if any(a[0] >= b[0] for a, b in zip(series, series[1:])):
        raise ValueError("Non-monotonic telemetry timestamps")
    result = {"samples": len(series), "spanMs": us / 1000.}
    for i, key in enumerate(FIELDS[1:-1]):
        values = [v[i] for _, v in series if v[i] is not None]
        result[key] = median(values) if values else None
    for i, key in enumerate(COUNTERS, len(FIELDS) - 1):
        values = [v[i] for _, v in series]
        valid = None not in values and min(values) >= 0 and all(a <= b for a, b in zip(values, values[1:]))
        result[key] = (values[-1] - values[0]) / us if valid else None
    return result


def describe(values):
    if not len(values) or not np.isfinite(values).all() or np.min(values) < 0:
        raise ValueError("Missing or invalid frame timestamps")
    q = np.percentile(values, [50, 95, 99], method="inverted_cdf")
    return dict(mean=float(values.mean()), p50=float(q[0]), p95=float(q[1]), p99=float(q[2]),
                worst=float(values.max()), worstRouteFrame=int(values.argmax()),
                over={k: int(np.sum(values > ms)) for k, ms in BUDGETS.items()})


def verified(path, sha, capture):
    report = read_json(path / "run.json")
    cfg, gpu = report["config"], report["gpu"]
    plan = Path(cfg["plan"])
    if cfg != read_json(path / "input.json") or cfg["playerSha256"] != sha or \
       cfg["planSha256"] != digest(plan) or cfg["parametersSha256"] != digest(path / "parameters.bin"):
        raise ValueError(f"Mismatched input or executable at {path}")
    if report["errors"] or report["warnings"] or cfg["fsr"] or report["external"]["calls"] or \
       cfg["validate"] != capture or bool(cfg["capture"]) != capture or bool(gpu["hostCopies"]) != capture:
        raise ValueError(f"Expected a clean native {'capture' if capture else 'timing run'} at {path}")
    steps = read_json(plan)["steps"]
    n = cfg["frames"]
    # Native Bistro runs every authored step. Guards contribute one check
    # for the arguments and a second one for each indexed draw.
    work = dict(submissions=n, draws=n*sum(s["op"] == "graphics" for s in steps),
                dispatches=n*sum(s["op"] == "compute" for s in steps),
                hierarchyReads=n*sum(s["op"] == "acquire" for s in steps),
                guardDispatches=n*sum(1+("indices" in s) for s in steps if "indirect" in s))
    if not 0 <= cfg["warmup"] < n or work["draws"] != 3*n or any(gpu[k] != v for k, v in work.items()):
        raise ValueError(f"Missing work at {path}")
    identity = {k: v for k, v in cfg.items() if k not in ("playerSha256", "output", "parameters")}
    identity.update({k: report[k] for k in ("adapter", "driverVersion", "apiVersion", "timestampNs",
                                             "uploadBytes", "textureBytes")})
    return dict(identity, **work), report


def measure(path, sha):
    identity, report = verified(path, sha, False)
    cfg = report["config"]
    if "lightingControl" in cfg or any(cfg[k] for k in ("steps", "memory", "firstFrame", "debug")):
        raise ValueError(f"Diagnostic run included at {path}")
    data = rows(path)
    if not len(data) or min(data["gpuMs"]) <= 0:
        raise ValueError(f"Missing GPU timestamps at {path}")
    clock = read_json(path / "process.json")
    if clock["endNs"] <= clock["startNs"] or clock["utcEndNs"] <= clock["utcStartNs"]:
        raise ValueError(f"Invalid process timestamps at {path}")
    result = {k: describe(data[k]) for k in METRICS}
    result.update(run=path.name, frames=len(data), clock=clock, gpu=report["gpu"],
                  startup={k: report[k] for k in ("planMs", "deviceMs", "pipelineMs", "uploadMs", "buildMs",
                                                   "hierarchyBytes", "scratchBytes")})
    return identity, result


def order_for(blocks):
    if blocks < 1:
        raise ValueError("Expected a positive number of blocks")
    return "".join(("ABBA", "BAAB")[i % 2] for i in range(blocks))


def compare(runs):
    if len(runs) % 4 or "".join(r["host"] for r in runs) != order_for(len(runs)//4):
        raise ValueError("Expected complete ABBA and BAAB blocks")
    result = {}
    for key in METRICS:
        result[key] = {}
        for stat in ("mean", "p50", "p95", "p99"):
            values = {label: [r[key][stat] for r in runs if r["host"] == label] for label in "AB"}
            delta = [b - a for a, b in zip(values["A"], values["B"], strict=True)]
            def at_order(first):
                return median(d for d, run in zip(delta, runs[::2], strict=True) if run["host"] == first)
            result[key][stat] = dict(A=median(values["A"]), B=median(values["B"]),
                                     pairedBminusA=median(delta), pairedAbs=median(map(abs, delta)),
                                     AB=at_order("A"), BA=at_order("B"))
    return result


def bench(args):
    root = args.root.resolve()
    if not all(re.fullmatch(r"[a-zA-Z0-9_-]+", name) for name in (args.tag, args.plan)) or \
       min(args.blocks, args.frames) < 1 or args.warmup < 0:
        raise ValueError("Invalid tag, frame or block count")
    settings = read_json(root / "package" / (args.plan + ".settings.json"))
    if settings.get("diagnostics") or "lightingControl" in settings or settings["fsr"] or settings["debug"] or \
       settings["entry"] not in ("pipeline", "probe-geometry"):
        raise ValueError("Use a normal native plan or geometry probe")
    exe = {"A": args.before.resolve(), "B": args.after.resolve()}
    players = {k: digest(v) for k, v in exe.items()}
    order = order_for(args.blocks)
    tags = [f"{args.tag}-{i:02}-{key}" for i, key in enumerate(order)]
    if any((root / "runs" / tag).exists() for tag in tags):
        raise FileExistsError("Use a fresh tag for each series")
    dest = root / "runs" / args.tag
    dest.mkdir(parents=True, exist_ok=False)
    runs = []
    reference = None
    if args.smi:
        adapter = subprocess.check_output([args.smi, "-i", args.gpu, "--query-gpu=name",
                                           "--format=csv,noheader"], text=True).strip()
    with telemetry(args.smi, dest / "gpu.csv", args.gpu):
        for tag, key in zip(tags, order):
            path = render(root, args.plan, tag, camera="route", frames=args.frames,
                          warmup=args.warmup, disable=args.disable, capture="none", player=exe[key])
            identity, result = measure(path, players[key])
            if args.smi and adapter != identity["adapter"]:
                raise ValueError("Telemetry GPU and Vulkan adapter names differ")
            if reference is None:
                reference = identity
            if identity != reference:
                raise ValueError("Changed workload, device or parameter stream")
            runs.append(dict(result, host=key))
    if args.smi:
        trace = list(samples(dest / "gpu.csv"))
        for run in runs:
            run["processSensors"] = sensors(trace, run["clock"])
    summary = dict(order=order, players=players, workload=reference, runs=runs, comparison=compare(runs))
    (dest / "comparison.json").write_text(json.dumps(summary, indent=2, allow_nan=False) + "\n")
    for key in METRICS:
        print(key, "P50", summary["comparison"][key]["p50"])
    print(dest / "comparison.json")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("plan")
    parser.add_argument("tag")
    parser.add_argument("--before", type=Path, required=True)
    parser.add_argument("--after", type=Path, required=True)
    parser.add_argument("--blocks", type=int, default=4, help="Four processes per block, alternating ABBA and BAAB")
    parser.add_argument("--frames", type=int, default=1800)
    parser.add_argument("--warmup", type=int, default=120)
    parser.add_argument("--disable", nargs="*", default=[])
    parser.add_argument("--smi", nargs="?", const="nvidia-smi", help="Record NVIDIA sensors during all runs")
    parser.add_argument("--gpu", default="0", help="GPU ID for nvidia-smi, default 0")
    bench(parser.parse_args())
