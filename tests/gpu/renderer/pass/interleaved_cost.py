"""Supplement the independent-process pass study with within-process ABBA and BAAB.

One process is one independent round. Blocks are not independent replicates.
Each route has its own live host and three frame slots on the same device.
"""
import argparse
import ctypes
import json
import os
from pathlib import Path
from statistics import median

import cost
from fixtures import sha, write


PAIRS = {k: cost.PAIRS[k] for k in ("host", "external")}
VERIFY = (6, 9, 2)
METRICS = ("active_p50", "active_p95", "active_p99", "wait_p95", "wall_p95", "latency_p95")


def jobs(info):
    for phase in ("validate", "measure"):
        for turn in range(1 if phase == "validate" else info["rounds"]):
            flip = bool(turn % 2) != info["reverse"]
            for n in (reversed(cost.TARGETS) if flip else cost.TARGETS):
                for kind in (reversed(PAIRS) if flip else PAIRS):
                    yield f"{phase}-{turn}-{n}-{kind}", phase, n, kind, PAIRS[kind][int(flip)]


def controls(info, phase):
    if phase == "validate":
        return (*VERIFY, -1)
    return info["warm"], info["frames"], info["groups"], info["cpuIndex"]


def analyze(doc, phase, n, kind, first, setup):
    warm, frames, groups, cpu = controls(setup, phase)
    fields = ("phase", "views", "route", "warm", "frames", "interleavedGroups", "cpuIndex", "periodUs", "slots")
    cost.check(tuple(doc[k] for k in fields) == (phase, n, first, warm, frames, groups, cpu, 0, 3)
               and len(doc["runs"]) == groups*4, "wrong interleaved workload")
    routes = PAIRS[kind]
    # Compare the first and second halves of every four blocks to measure
    # repeat variation on each route, including both orders in each half.
    samples = {(route, rep): [] for route in routes for rep in range(2)}
    work = {}
    for i, block in enumerate(doc["runs"]):
        group, pos = divmod(i, 4)
        index = routes.index(first) ^ (group % 2) ^ int(pos in (1, 2))
        route = routes[index]
        view = dict(doc, route=route, runs=[block])
        cost.verify_run(view)
        counters = cost.counters(block)
        cost.check(work.setdefault(route, counters) == counters, "changed counters within a lane")
        if i == 0:
            reference = view
        else:
            cost.same_work(reference, view)
        samples[route, pos//2].extend(block["samples"])
    cost.check(all(len(x) == groups*frames for x in samples.values()), "unbalanced samples")
    if phase == "validate":
        return work, None
    parts = {k: cost.process({"runs": [{"samples": data}]}) for k, data in samples.items()}
    metrics = {}
    for field in METRICS:
        a, b, c, d = (parts[route, rep][field] for route in routes for rep in range(2))
        metrics[field] = dict(direct=(a+b)/2, plugin=(c+d)/2, delta=(c+d-a-b)/2, repeat=[abs(a-b), abs(c-d)])
    wall = {route: sum(parts[route, r]["wall_over90Hz"] for r in range(2)) for route in routes}
    return work, dict(first=first, metrics=metrics, over90=wall)


def verify(folder):
    info = json.loads((folder/"setup.json").read_bytes())
    files = json.loads((folder/"files.json").read_bytes())
    cost.check(info["script"] == sha(Path(__file__)) and info["cost"] == sha(Path(cost.__file__)),
               "evaluator changed")
    cost.verify_controls(info)
    cost.check(info["periodUs"] == 0 and info["disableImplicit"] and
               type(info["reverse"]) is bool and info["rounds"] >= 6 and info["rounds"] % 2 == 0 and
               info["groups"] >= 2 and info["groups"] % 2 == 0 and info["warm"] >= 6 and info["frames"] >= 30,
               "invalid controls")
    cost.check(list(files) == [job[0] for job in jobs(info)], "incorrect execution order")
    records, work, device = {}, {}, {}
    for name, phase, n, kind, first in jobs(info):
        path = folder/(name+".json")
        cost.check(files[name] == sha(path), "file changed", path)
        doc = json.loads(path.read_bytes())
        for field in ("driver", "device", "luid", "api"):
            cost.check(device.setdefault(field, doc[field]) == doc[field], "device changed")
        counters, record = analyze(doc, phase, n, kind, first, info)
        key = f"{kind}-{n}"
        work_key = phase+"-"+key
        cost.check(work.setdefault(work_key, counters) == counters, "changed work across rounds")
        if record:
            records.setdefault(key, []).append(record)
    report = {}
    for key, rows in records.items():
        metrics = {}
        for field in METRICS:
            values = [x["metrics"][field] for x in rows]
            noise = [r for v in values for r in v["repeat"]]
            delta = [v["delta"] for v in values]
            metrics[field] = dict(delta=median(delta), repeatP90=cost.percentile(noise, 90),
                                  interval=cost.median_interval(delta), positive=sum(x > 0 for x in delta),
                                  direct=median(v["direct"] for v in values), plugin=median(v["plugin"] for v in values))
        m = metrics["active_p95"]
        target = cost.TARGETS[int(key.split("-")[1])]
        report[key] = dict(metrics=metrics, rounds=rows, target=target,
                           wallOver90=sum(sum(x["over90"].values()) for x in rows))
        print(key, "delta", round(m["delta"], 3), "repeat", round(m["repeatP90"], 3), "target", target)
    result = dict(device=device, cases=report, work=work, processes=len(files),
                  setup=sha(folder/"setup.json"), files=sha(folder/"files.json"))
    write(folder/"verified.json", result)
    return info, result


def run(args):
    root = args.out
    ready = json.loads((args.plans/"ready.json").read_bytes())
    project = Path(ready["project"])
    cost.check(ready["host"] == sha(args.host), "revalidate the host")
    controls_info = dict(groups=args.groups, rounds=args.rounds, reverse=args.reverse,
                         cpuIndex=args.cpu_index, periodUs=0, disableImplicit=True, affinity=args.affinity,
                         warm=args.warm, frames=args.frames, inputs=cost.workload(project), host=ready["host"],
                         script=sha(Path(__file__)), cost=sha(Path(cost.__file__)))
    cost.verify_controls(controls_info)
    cost.check(args.rounds >= 6 and args.rounds % 2 == 0 and args.warm >= 6 and args.frames >= 30 and
               2 <= args.groups <= 100 and args.groups % 2 == 0 and
               (args.warm+args.frames) % 3 == 0 and args.groups*4*(args.warm+args.frames) <= 250000,
               "invalid segment size or repeat count")
    if args.affinity:
        pin = ctypes.WinDLL("kernel32", use_last_error=True).SetProcessAffinityMask
        pin.argtypes = (ctypes.c_void_p, ctypes.c_size_t)
        cost.check(pin(-1, args.affinity), "invalid process affinity")
    root.mkdir(parents=True, exist_ok=False)
    write(root/"setup.json", controls_info)
    files = {}
    for name, phase, n, kind, first in jobs(controls_info):
        plan = project/f"{cost.KINDS[first]}-{n}-0.ir.json"
        warm, frames, groups, cpu = controls(controls_info, phase)
        path = root/(name+".json")
        env = dict(os.environ, STUDIO_D3D12_TIMESTAMPS="0")
        if phase == "measure":
            env["VK_LOADER_LAYERS_DISABLE"] = "~implicit~"
            for k in ("VK_INSTANCE_LAYERS", "VK_LAYER_VALIDATE_SYNC", "VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC"):
                env.pop(k, None)
        cost.invoke([args.host, first, n, plan, plan, phase, warm, frames, groups, path,
                     cpu, 0, "--interleave"], env=env, log=path.with_suffix(".log"))
        analyze(json.loads(path.read_bytes()), phase, n, kind, first, controls_info)
        files[name] = sha(path)
        print(name, flush=True)
    cost.check(sha(args.host) == ready["host"] and controls_info["inputs"] == cost.workload(project),
               "host or workload changed")
    write(root/"files.json", files)
    verify(root)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--verify", type=Path, help="reverse run to verify together with --out")
    parser.add_argument("--plans", type=Path)
    parser.add_argument("--host", type=Path)
    parser.add_argument("--rounds", type=int, default=6)
    parser.add_argument("--groups", type=int, default=40)
    parser.add_argument("--warm", type=int, default=45)
    parser.add_argument("--frames", type=int, default=270)
    parser.add_argument("--cpu-index", type=int, default=-1)
    parser.add_argument("--affinity", type=lambda x: int(x, 0), default=0)
    parser.add_argument("--reverse", action="store_true")
    o = parser.parse_args()
    o.out = o.out.resolve()
    if o.verify:
        a, x = verify(o.out)
        b, y = verify(o.verify.resolve())
        cost.check(a.pop("reverse") is False and b.pop("reverse") is True and a == b and
                   x["device"] == y["device"] and x["work"] == y["work"], "orders differ")
    else:
        if not o.host or not o.plans:
            parser.error("--host and --plans required to run")
        o.host = o.host.resolve()
        run(o)


if __name__ == "__main__":
    main()
