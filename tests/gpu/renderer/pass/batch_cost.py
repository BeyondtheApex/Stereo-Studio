"""Compare identical per-view D3D12 work with one or two views per submission.

This optional experiment deliberately changes the number of physical batches.
The independent-instance ABI benchmark in cost.py retains width one.
"""
import argparse
import copy
import ctypes
import json
from pathlib import Path
import shutil
from statistics import median

import cost
from fixtures import sha, write

WIDTH = {"split": 1, "repeat": 1, "batch": 2}
SIZES = (2, 20)
ORDER = (("split", "repeat", "batch"), ("repeat", "batch", "split"), ("batch", "split", "repeat"))


def plans(document):
    """Regroup only the independent, identically configured synthetic filters."""
    result = copy.deepcopy(document)
    steps = result["steps"]
    first = steps[0]
    views = []
    for step in steps:
        cost.check(step["op"] == "external" and step["batchWidth"] == 1 and
                   step["extension"] == first["extension"] and step["config"] == first["config"],
                   "incompatible source steps")
        views.extend(step["bindings"])
    n = len(views)
    cost.check(n in SIZES and first["extension"]["name"] == "prism" and
               first["extension"]["views"]["maxBatch"] == 2 and
               len({v["id"] for v in views}) == n and
               [p["view"]["index"] for v in views for p in v["ports"]] == list(range(4*n)),
               "expected independent image and buffer inputs per view")
    result["steps"] = []
    for i in range(0, n, 2):
        step = copy.deepcopy(steps[0 if n == 2 else i])
        step.update(batchWidth=2, bindings=views[i:i+2])
        result["steps"].append(step)
    return result


def schedule(reverse):
    for turn in range(6):
        order = ORDER[turn % 3]
        if (turn >= 3) != reverse:
            order = order[::-1]
        for n in (SIZES[::-1] if bool(turn % 2) != reverse else SIZES):
            for arm in order:
                yield f"cpu-{turn}-{n}-{arm}", "measure", n, arm
    for n in SIZES:
        for arm in (("batch", "split") if reverse else ("split", "batch")):
            yield f"gpu-{n}-{arm}", "gpu", n, arm


def verify_case(doc, n, arm, phase, setup):
    width = WIDTH[arm]
    cost.check(doc["views"] == n and doc["route"] == "plugin" and doc["phase"] == phase and
               doc["slots"] == 3 and len(doc["runs"]) == 1, "wrong trial")
    validation = phase == "validate"
    cost.check((doc["warm"], doc["frames"]) == ((6, 9) if validation else
               (setup["warm"], setup["frames"])), "changed duration")
    cost.check((doc["cpuIndex"], doc["periodUs"]) == (-1 if validation else setup["cpuIndex"], 0),
               "changed controls")
    cost.verify_run(doc, width)
    r = doc["runs"][0]
    cost.check(r["extensions.importedBytes"] > 0 and r["extensions.persistentBytes"] > 0,
               "missing allocation accounting")
    cost.check(r["extensions.internalBarriers"] == (8*n+n//width)*doc["frames"],
               "unexpected internal barriers")
    return r


def verify(folder):
    info = json.loads((folder/"setup.json").read_bytes())
    files = json.loads((folder/"files.json").read_bytes())
    cost.check(info["script"] == sha(Path(__file__)) and info["cost"] == sha(Path(cost.__file__)),
               "changed evaluator")
    cost.verify_controls(info)
    for arm in ("split", "batch"):
        cost.check(cost.workload(folder/arm) == info[arm], "changed plans", arm)
    for n in SIZES:
        name = f"prism-{n}-0.ir.json"
        cost.check(plans(json.loads((folder/"split"/name).read_bytes())) ==
                   json.loads((folder/"batch"/name).read_bytes()), "unrelated plan change", n)
    expected = [(f"check-{n}-{arm}", "validate", n, arm) for n in SIZES for arm in ("split", "batch")]
    expected.extend(schedule(info["reverse"]))
    cost.check(list(files) == [name for name, *_ in expected], "changed order")
    trials = {n: {} for n in SIZES}
    fixed, identity = {}, {}
    summary = {}
    for name, phase, n, arm in expected:
        path = folder/(name+".json")
        cost.check(sha(path) == files[name], "changed trial", name)
        doc = json.loads(path.read_bytes())
        row = verify_case(doc, n, arm, phase, info)
        for key in ("driver", "device", "luid", "api"):
            cost.check(identity.setdefault(key, doc[key]) == doc[key], "different device")
        # Instance, barrier, task, query and submission counts may change.
        for key in ("initialUpload", "resources.peakBytes", "graph.resources", "extensions.importedBytes",
                    "extensions.dispatches", "extensions.ownershipBarriers", "verifiedBytes"):
            cost.check(fixed.setdefault((phase, n, key), row[key]) == row[key], "work changed", key)
        if phase == "validate":
            continue
        meta = summary.setdefault(n, {"gpu": {}, "work": {}, "cpu": {}})
        if phase == "gpu":
            meta["gpu"][arm] = cost.process(doc)
            meta["work"][arm] = cost.counters(row)
        else:
            trials[n].setdefault(int(name.split("-")[1]), {})[arm] = cost.process(doc)
    for n, cases in trials.items():
        report = summary[n]["cpu"]
        for metric in ("active_p95", "wait_p95", "wall_p95", "latency_p95", "prepareUs", "firstUs"):
            base, twin, candidate = [[case[k][metric] for case in cases.values()] for k in WIDTH]
            noise = [abs(a-b) for a, b in zip(base, twin)]
            delta = [c-(a+b)/2 for a, b, c in zip(base, twin, candidate)]
            report[metric] = dict(split=median(base), repeat=median(twin), batch=median(candidate),
                                  delta=median(delta), repeatP90=cost.percentile(noise, 90),
                                  faster=sum(v < 0 for v in delta), byRound=delta)
        summary[n]["over90"] = {k: sum(c[k]["wall_over90Hz"] for c in cases.values()) for k in WIDTH}
        print(n, "wall P95", report["wall_p95"])
    result = dict(setup=sha(folder/"setup.json"), files=sha(folder/"files.json"), identity=identity,
                  processes=len(files), results=summary)
    write(folder/"verified.json", result)
    return info, result


def run(o):
    ready = json.loads((o.plans/"ready.json").read_bytes())
    cost.check(sha(o.host) == ready["host"], "changed host")
    project = Path(ready["project"])
    o.out.mkdir(parents=True, exist_ok=False)
    for arm in ("split", "batch"):
        root = o.out/arm
        shutil.copytree(project/"filters/prism", root/"filters/prism")
        for n in SIZES:
            name = f"prism-{n}-0.ir.json"
            doc = json.loads((project/name).read_bytes())
            write(root/name, plans(doc) if arm == "batch" else doc)
            cost.invoke([o.node, cost.ENGINE/"authoring/build.mjs", "--renderer", "--verify", root/name])
    setup = dict(host=ready["host"], script=sha(Path(__file__)), cost=sha(Path(cost.__file__)),
                 warm=o.warm, frames=o.frames, reverse=o.reverse, cpuIndex=o.cpu_index, periodUs=0,
                 affinity=o.affinity, disableImplicit=True, split=cost.workload(o.out/"split"),
                 batch=cost.workload(o.out/"batch"))
    cost.verify_controls(setup)
    cost.check(o.warm >= 6 and o.frames >= 30, "insufficient measurements")
    write(o.out/"setup.json", setup)
    if o.affinity:
        pin = ctypes.WinDLL("kernel32", use_last_error=True).SetProcessAffinityMask
        pin.argtypes = (ctypes.c_void_p, ctypes.c_size_t)
        cost.check(pin(-1, o.affinity), "invalid process affinity")
    jobs = {}
    for n in SIZES:
        for arm in ("split", "batch"):
            name = f"check-{n}-{arm}"
            path = o.out/(name+".json")
            doc = cost.launch(o.host, o.out/arm, "plugin", n, "validate", 6, 9, 0, path,
                              width=WIDTH[arm])
            verify_case(doc, n, arm, "validate", setup)
            jobs[name] = sha(path)
    for name, phase, n, arm in schedule(o.reverse):
        path = o.out/(name+".json")
        doc = cost.launch(o.host, o.out/("split" if arm == "repeat" else arm), "plugin", n,
                          phase, o.warm, o.frames, 0, path, o, width=WIDTH[arm])
        verify_case(doc, n, arm, phase, setup)
        jobs[name] = sha(path)
        print(name, flush=True)
    cost.check(sha(o.host) == setup["host"], "changed executable")
    write(o.out/"files.json", jobs)
    verify(o.out)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--verify", type=Path, help="opposite-order directory to verify alongside --out")
    parser.add_argument("--host", type=Path)
    parser.add_argument("--plans", type=Path)
    parser.add_argument("--node", default="node")
    parser.add_argument("--warm", type=int, default=180)
    parser.add_argument("--frames", type=int, default=2160)
    parser.add_argument("--reverse", action="store_true")
    parser.add_argument("--affinity", type=lambda value: int(value, 0), default=0)
    parser.add_argument("--cpu-index", type=int, default=-1)
    parser.set_defaults(period_us=0, disable_implicit=True)
    o = parser.parse_args()
    o.out = o.out.resolve()
    if o.verify:
        a, x = verify(o.out)
        b, y = verify(o.verify.resolve())
        cost.check(a.pop("reverse") is False and b.pop("reverse") is True and a == b and
                   x["identity"] == y["identity"], "unmatched batches")
        for n in SIZES:
            cost.check(x["results"][n]["work"] == y["results"][n]["work"], "different GPU work")
    else:
        if not o.plans or not o.host:
            parser.error("--host and --plans are required to run")
        o.host = o.host.resolve()
        run(o)


if __name__ == "__main__":
    main()
