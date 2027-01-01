"""Paired whole-graph time, isolated timestamp passes and command checks."""
import argparse
import json
import math
from pathlib import Path
import re
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from paired import calls, compare, digest, dump, execute, quantiles, require, schedule

CASES = {"geometry": ("Rebuild", "Shapes"), "groups": ("Inline", "Callable"),
         "coverage": ("MaskQuery", "MaskHit")}
CASES.update({f"mesh-{label}{n}": (f"Index{n}", f"{label}{n}")
              for label in ("Direct", "Indirect", "Task", "TaskIndirect") for n in (8, 64)})
FIELDS = ("record_ms", "gpu_ms", "wait_ms", "frame_ms")


def process(binary, plan, folder, kind, n, warm=0):
    mode = "--time" if kind == "api" else "--" + kind
    text = execute([binary, plan, mode, str(n + warm)], folder, kind)
    require(text is not None, "Missing capability", plan)
    return decode(folder, text, kind, n, warm)


def decode(folder, text, kind, n, warm):
    require("validation=0" in text, "Unexpected validation layer", folder)
    device = re.search(r"^device=.*$", text, re.M).group()
    stats = re.search(r"^load_ms=.*$", text, re.M).group().split()
    values = {k: float(v) for k, v in (s.split("=") for s in stats)}
    require(values["submissions"] == n + warm, "Submission count", folder)
    rows = [dict(zip(FIELDS, map(float, row.split()), strict=True))
            for row in re.findall(r"^sample (.*)$", text, re.M)]
    require(len(rows) == n + warm, "Sample count", folder)
    for r in rows:
        require(all(math.isfinite(v) and 0 <= v < 120000 for v in r.values()) and
                (r["gpu_ms"] > 0) == (kind == "ticks"), "Invalid timestamps", folder, r)
    stat = quantiles(rows[warm:], FIELDS)
    for field in FIELDS:
        v = sorted(r[field] for r in rows[warm:])
        stat[field].update(p99=v[math.ceil(.99*n)-1], worst=v[-1],
                           over90=sum(t > 1000/90 for t in v), overReserve=sum(t > 700/90 for t in v))
    for field in ("load_ms", "create_ms", "total_ms"):
        stat[field] = dict.fromkeys(("p50", "p95", "p99"), values[field])
    return dict(device=device, cost=values, metrics=stat, log=digest(folder/"run.log"))


def check_commands(folder, suite, key, n):
    actual = calls(folder)
    expected = dict(vkQueueSubmit2=n, vkWaitSemaphores=n, vkQueueWaitIdle=0, vkDeviceWaitIdle=1,
                    vkCmdCopyImageToBuffer=0, vkCmdWriteTimestamp2=0, vkCreateQueryPool=0)
    if suite.startswith("mesh-"):
        indexed = key.startswith("Index")
        indirect = "Indirect" in key
        compute = 1 if key.endswith("8") else 3
        # Packed indirect grid or validated index range each takes two dispatches.
        expected.update(vkCmdDrawIndexedIndirect=n if indexed else 0,
                        vkCmdDrawMeshTasksEXT=0 if indexed or indirect else n,
                        vkCmdDrawMeshTasksIndirectEXT=n if indirect else 0,
                        vkCmdDispatch=n*(compute+(2 if indexed or indirect else 0)),
                        vkCreateGraphicsPipelines=1, vkCmdBeginRendering=n, vkCmdEndRendering=n)
    if suite == "geometry":
        expected.update(vkCmdDrawIndexed=3*n, vkCmdDispatch=n*(1 if key == "Raster" else 2),
                        vkCmdBuildAccelerationStructuresKHR=0 if key == "Raster" else 4*n,
                        vkCreateAccelerationStructureKHR=0 if key == "Raster" else 8)
    if suite == "coverage":
        expected.update(vkCmdDrawIndexed=6*n, vkCmdTraceRaysKHR=n if key == "MaskHit" else 0,
                        vkCmdDispatch=n if key == "MaskQuery" else 0,
                        vkCmdBuildAccelerationStructuresKHR=3, vkCreateAccelerationStructureKHR=3,
                        vkCreateRayTracingPipelinesKHR=int(key == "MaskHit"))
    if suite == "groups":
        expected.update(vkCmdDraw=n, vkCmdTraceRaysKHR=n, vkCmdBuildAccelerationStructuresKHR=3,
                        vkCreateAccelerationStructureKHR=3, vkCreateRayTracingPipelinesKHR=1,
                        vkCmdSetRayTracingPipelineStackSizeKHR=n,
                        vkGetRayTracingShaderGroupStackSizeKHR=7 if key == "Callable" else 6)
    require(all(actual[k] == v for k, v in expected.items()), "Unexpected commands", key,
            {k: (actual[k], v) for k, v in expected.items() if actual[k] != v})
    return dict(actual)


def audit(folder):
    report = json.loads((folder/"report.json").read_bytes())
    suite = report["suite"]
    left, right = CASES[suite]
    inputs = folder.parent/"inputs"
    if inputs.is_dir():
        for name, value in report["plans"].items():
            require(digest(inputs/(name+".ir.json")) == value, "Input digest", name)
    def read(path, kind, n, warm=0):
        return decode(path, (path/"run.log").read_text(encoding="utf8", errors="replace"), kind, n, warm)
    records = []
    if "paired" in report:
        for kind, turn, role, key in schedule([("time", left, right), ("ticks", left, right)], 6):
            here = folder/f"{kind}-{turn}-{role}-{key}"
            parsed = read(here, kind, report["frames"], report["warm"])
            records.append(dict(case=kind, role=role, turn=turn, name=key, **parsed))
        require(report["paired"] == compare(records, FIELDS + ("load_ms", "create_ms", "total_ms"),
                                            measures=("p50", "p95", "p99")), "Paired result mismatch")
    else:
        for key in report["plans"]:
            here = folder/key
            records.append(dict(name=key, **read(here, "api", 7), calls=check_commands(here, suite, key, 7)))
    require(records == report["records"], "Process results mismatch")
    print("verified", suite, len(records), folder)


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "--audit":
        audit(Path(sys.argv[2]))
        return
    p = argparse.ArgumentParser()
    p.add_argument("--suite", choices=CASES, default="geometry")
    p.add_argument("--exe", type=Path, required=True)
    p.add_argument("--inputs", type=Path, required=True)
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--api", action="store_true")
    p.add_argument("--frames", type=int, default=600)
    p.add_argument("--warm", type=int, default=60)
    args = p.parse_args()
    binary, inputs, out = args.exe.resolve(), args.inputs.resolve(), args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    left, right = CASES[args.suite]
    plans = {k: inputs / (k+".ir.json") for k in (left, right)}
    if args.api and args.suite == "geometry":
        plans["Raster"] = inputs / "Raster.ir.json"
    report = dict(suite=args.suite, executable=digest(binary),
                  plans={name: digest(file) for name, file in plans.items()}, records=[])
    if args.api:
        for name, plan in plans.items():
            folder = out/name
            run = process(binary, plan, folder, "api", 7)
            report["records"].append(dict(name=name, **run, calls=check_commands(folder, args.suite, name, 7)))
    else:
        report.update(warm=args.warm, frames=args.frames)
        for kind, turn, role, key in schedule([("time", left, right), ("ticks", left, right)], 6):
            name = f"{kind}-{turn}-{role}-{key}"
            run = process(binary, plans[key], out/name, kind, args.frames, args.warm)
            report["records"].append(dict(case=kind, role=role, turn=turn, name=key, **run))
        report["paired"] = compare(report["records"], FIELDS + ("load_ms", "create_ms", "total_ms"),
                                   measures=("p50", "p95", "p99"))
    require(len({r["device"] for r in report["records"]}) == 1, "Different devices")
    dump(out/"report.json", report)
    print("verified", args.suite, len(report["records"]), out/"report.json")


if __name__ == "__main__":
    main()
