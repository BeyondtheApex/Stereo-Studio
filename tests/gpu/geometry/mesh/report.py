"""Recompute all paired values and validate the joint API/input evidence."""
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2]/"trace"))
from measure import CASES, audit, digest, require


def modules(value):
    if isinstance(value, dict):
        if {"entry", "stage", "module"} <= value.keys():
            yield value["module"]
        for v in value.values():
            yield from modules(v)
    if isinstance(value, list):
        for v in value:
            yield from modules(v)


def row(pair):
    return "/".join(str(round(pair[k]*1000, 3)) for k in ("base", "candidate", "delta", "control_abs")) + \
           f"/{pair['faster']}"


def joint(root):
    inputs = root/"inputs"
    binaries, devices, plans, shaders = set(), set(), set(), set()
    summary = []
    for suite, (baseline, name) in CASES.items():
        if not suite.startswith("mesh-"):
            continue
        for label in ("api", "timing"):
            path = root/label/name
            audit(path)
            data = json.loads((path/"report.json").read_bytes())
            require(data["suite"] == suite and set(data["plans"]) == {baseline, name}, "Wrong workload", path)
            binaries.add(data["executable"])
            for case, checksum in data["plans"].items():
                plan = inputs/(case+".ir.json")
                require(digest(plan) == checksum, "Plan changed", plan)
                if case not in plans:
                    plans.add(case)
                    shaders.update(modules(json.loads(plan.read_bytes())))
            devices.update(p["device"] for p in data["records"])
        require(data["frames"] == 600 and data["warm"] == 60, "Unexpected duration", name)
        p = data["paired"]
        summary.append((name, row(p["time"]["record_ms_p95"]), row(p["ticks"]["gpu_ms_p95"]),
                        row(p["time"]["frame_ms_p95"]), row(p["time"]["total_ms_p50"])))
    require(len(binaries) == len(devices) == 1 and len(plans) == 10, "Different devices or binaries")
    for module in shaders:
        path = inputs/".studio"/"renderer"/(module+".spv")
        require(digest(path) == module, "Changed module", path)
    print(*devices, *binaries, "plans", len(plans), "modules", len(shaders))
    print("us, base/candidate/delta/control/faster", "record_p95", "gpu_p95", "frame_p95", "total_p50")
    for values in summary:
        print(*values)


if __name__ == "__main__":
    joint(Path(sys.argv[1]))
