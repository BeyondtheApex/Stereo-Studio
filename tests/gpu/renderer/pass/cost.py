"""Build, verify and compare the fixed three-slot external-pass workloads.

Validation and timestamps are separate executions. A formal run always includes
the old plain renderer, the two statically linked controls, and both DLL paths.
"""
import argparse
import copy
import json
import math
import os
from pathlib import Path
import shutil
from statistics import median
import subprocess
import tempfile

from fixtures import package, sha, write

ROOT = Path(__file__).resolve().parent
ENGINE = ROOT.parents[3]
KINDS = {"before": "off", "off": "off", "static": "pigment", "dll": "pigment",
         "cross": "prism", "plugin": "prism"}
TARGETS = {1: 5, 2: 10, 20: 100}
PAIRS = {"disabled": ("before", "off"), "host": ("static", "dll"),
         "external": ("cross", "plugin"), "transport": ("static", "cross")}
COLUMNS = ("active", "wait", "wall", "latency", "gpu", "external")
WORK = ("submissions", "dispatches", "draws", "copies", "resources.copiedBytes",
        "resources.readbackBytes", "resources.uploadBytes", "resources.views", "resources.allocations",
        "resources.peakBytes", "initialUpload", "graph.tasks", "graph.resources", "graph.batches",
        "graph.imageBarriers", "graph.bufferBarriers", "graph.coalesced")
EXTRA = ("instances", "created", "calls", "submitted", "resets", "dispatches",
         "historyBarriers", "ownershipBarriers", "queueSubmissions", "hostPrefixes",
         "recoverySubmissions", "gpuWaits", "internalBarriers", "copyBytes", "importedBytes",
         "importedHandles", "persistentBytes", "workspaceBytes")


def check(cond, *detail):
    if not cond:
        raise RuntimeError(detail)


def invoke(args, reject="", env=None, log=None):
    cmd = list(map(str, args))
    p = subprocess.run(cmd, cwd=ENGINE, capture_output=True, text=True, encoding="utf8",
                       errors="replace", env=env, timeout=120)
    output = p.stdout + p.stderr
    if log:
        log.write_text(subprocess.list2cmdline(cmd) + "\n" + output, encoding="utf8")
    if reject:
        check(p.returncode == 1 and reject in output, cmd, reject, output[-2000:])
    else:
        check(not p.returncode and "Validation Error" not in output, cmd, p.returncode, output[-3000:])


def bake(opts, root):
    build = [opts.node, ENGINE / "authoring/build.mjs", "--renderer"]
    for name in ("Cost.ts", "Filter.slang", "Scene.slang", "shaders.json"):
        shutil.copyfile(ROOT / name, root / name)
    binaries = {"prism": opts.prism, "pigment": opts.single}
    for key, path in binaries.items():
        package(root, key, path)
    shutil.copyfile(ROOT / "filters/index.ts", root / "filters/index.ts")
    for kind in sorted(set(KINDS.values())):
        for count in TARGETS:
            # The second project version is only needed by the churn test.
            for seed in ((0, 13) if count == 2 else (0,)):
                settings = dict(mode=kind, count=count, seed=seed)
                (root / "settings.ts").write_text("export const settings=" + json.dumps(settings) + " as const\n")
                name = f"{kind}-{count}-{seed}"
                invoke([*build, root / "Cost.ts", "--project-root", root, "--shaders", root / "shaders.json",
                        "--out", root / (name + ".ir.json")], log=root / (name + ".log"))
                print("baked", name, flush=True)
    for key, path in binaries.items():
        shutil.copyfile(path, root / "filters" / key / (key + ".dll"))

    original = json.loads((root / "prism-2-0.ir.json").read_bytes())
    invalid = root / "Rejected.ir.json"
    for mutation, error in (
        (lambda a, b: b[0].update(view=a[0]["view"]), "resource spans independent queue batches"),
        (lambda a, b: a[3]["view"].update(count=12), "partial queue ownership"),
        (lambda a, b: b[3]["view"].update(first=4, count=12), "unclaimed queue interval"),
    ):
        doc = copy.deepcopy(original)
        step = next(s for s in doc["steps"] if s["op"] == "external")
        mutation(*(v["ports"] for v in step["bindings"]))
        write(invalid, doc)
        invoke([*build, "--verify", invalid], reject=error)
        invoke([opts.checker, "--check", invalid], reject=error)
        print("dual rejection", error, flush=True)


def verify_run(data, width=1):
    n, frames, route, phase = (data[k] for k in ("views", "frames", "route", "phase"))
    queue = route in ("cross", "plugin")
    off = route == "off"
    check(width == 1 or (width == 2 and route == "plugin" and n % 2 == 0), "unsupported batch")
    instances = n // width
    calls = instances * frames
    dispatches = n * frames
    read = phase == "validate"
    for r in data["runs"]:
        def eq(key, expected):
            check(r[key] == expected, route, n, phase, key, r[key], expected)
        eq("verifiedBytes", (data["warm"] + frames) * n * (8192 + 16) if read else 0)
        eq("submissions", frames)
        eq("draws", 0)
        eq("dispatches", dispatches if off else 0)
        eq("copies", 0)
        if not read:
            # The plain shader has one explicitly initialized, read/write
            # uint per eye. Its original reset upload must stay identical.
            eq("resources.uploadBytes", 4*dispatches if off else 0)
            for k in ("resources.copiedBytes", "resources.readbackBytes",
                      "resources.views", "resources.allocations"):
                eq(k, 0)
        if route != "off":
            check("extensions.instances" in r, "missing extension accounting", route)
        if "extensions.instances" in r:
            eq("extensions.libraries", int(route in ("dll", "plugin")))
            for k in ("instances", "created"):
                eq("extensions." + k, 0 if off else instances)
            eq("extensions.dispatches", 0 if off else dispatches)
            for k in ("calls", "submitted"):
                eq("extensions." + k, 0 if off else calls)
            eq("extensions.hostPrefixes", frames if queue else 0)
            for k in ("queueSubmissions", "gpuWaits"):
                eq("extensions." + k, calls if queue else 0)
            eq("extensions.historyBarriers", (frames if n == 2 else calls) if not off and not queue else 0)
            eq("extensions.ownershipBarriers", 8 * dispatches if queue else 0)
            eq("extensions.importedHandles", 12 * n + 2 * instances if queue else 0)
            for k in ("copyBytes", "recoverySubmissions", "resets"):
                eq("extensions." + k, 0)
        check(len(r["samples"]) == frames, "missing samples")
        for active, wait, wall, latency, gpu, dx in r["samples"]:
            check(all(type(x) is int for x in (active, wait, wall, latency)) and
                  active > 0 and wait >= 0 and active + wait == wall and latency >= wall, "inconsistent frame")
            check(all(math.isfinite(x) and x >= 0 for x in (gpu, dx)), "invalid timestamp")
            check((gpu > 0) == (phase == "gpu") and (dx > 0) == (phase == "gpu" and queue),
                  "wrong timing configuration", gpu, dx, route, phase)


def same_work(a, b):
    keys = ["luid", "driver", "device", "api", "views", "slots", "frames", "warm", "phase"]
    check(all(a[k] == b[k] for k in keys), "measurements from different devices or inputs")
    check(len(a["runs"]) == len(b["runs"]), "different epochs")
    if KINDS[a["route"]] != KINDS[b["route"]]:
        return
    for first, second in zip(a["runs"], b["runs"]):
        keys = list(WORK)
        if a["route"] != "off":
            keys += ["extensions." + k for k in EXTRA]
        different = {k: (first[k], second[k]) for k in keys if first[k] != second[k]}
        check(not different, a["route"], b["route"], a["views"], different)


def launch(host, root, route, count, phase, warm, frames, changes, path, controls=None, *, width=1):
    kind = KINDS[route]
    doc = root / f"{kind}-{count}-0.ir.json"
    other = root / f"{kind}-{count}-13.ir.json" if changes else doc
    command = [host, "off" if route == "before" else route, count, doc, other,
               phase, warm, frames, changes, path]
    if controls is not None and (controls.cpu_index >= 0 or controls.period_us):
        command.extend((controls.cpu_index, controls.period_us))
    env = os.environ.copy()
    env["STUDIO_D3D12_TIMESTAMPS"] = "1" if phase == "gpu" else "0"
    if phase != "validate":
        if controls is not None and controls.disable_implicit:
            env["VK_LOADER_LAYERS_DISABLE"] = "~implicit~"
        for k in ("VK_INSTANCE_LAYERS", "VK_LAYER_VALIDATE_SYNC", "VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC"):
            env.pop(k, None)
    invoke(command, env=env, log=path.with_suffix(".log"))
    data = json.loads(path.read_bytes())
    verify_run(data, width)
    return data


def check_recording(project):
    """Exercise the audit on actual fixture output, without changing the frozen files."""
    def reject(fn, reason):
        try:
            fn()
        except RuntimeError as error:
            check(reason in str(error), "unexpected diagnostic", error)
            return
        raise RuntimeError("accepted invalid measurement: " + reason)

    original = json.loads((project / "measure-2-plugin.json").read_bytes())
    for key, delta in (("extensions.queueSubmissions", 1), ("resources.readbackBytes", 4)):
        bad = copy.deepcopy(original)
        bad["runs"][0][key] += delta
        reject(lambda: verify_run(bad), key)
    bad = copy.deepcopy(original)
    bad["runs"][0]["samples"][0][2] += 1
    reject(lambda: verify_run(bad), "inconsistent frame")
    bad = copy.deepcopy(original)
    bad["runs"][0]["samples"][0][5] = float("nan")
    reject(lambda: verify_run(bad), "invalid timestamp")
    bad = copy.deepcopy(original)
    bad["runs"][0]["graph.batches"] += 1
    reject(lambda: same_work(original, bad), "graph.batches")
    reject(lambda: verify_controls(dict(cpuIndex=3, affinity=4)), "timing controls")
    reject(lambda: verify_controls(dict(periodUs=-1)), "timing controls")
    check(median_interval(list(range(5))) is None and
          median_interval([6, 2, 5, 1, 3, 4]) == dict(low=1, high=6, coverage=0.96875, rounds=6),
          "incorrect sign interval")
    print("checked altered counters, frame accounting, timestamps, affinity and sign interval", flush=True)


def prepare(o):
    o.out.mkdir(parents=True, exist_ok=True)
    project = Path(tempfile.mkdtemp(dir=o.out, prefix="work-"))
    print("project", project, flush=True)
    bake(o, project)
    for count in TARGETS:
        peers = {}
        for route in list(KINDS)[1:]:
            host = o.plain if route == "off" else o.host
            for phase in ("validate", "measure", "gpu"):
                changes = 2 if phase == "validate" and count == 2 else 0
                path = project / f"{phase}-{count}-{route}.json"
                run = launch(host, project, route, count, phase, 6, 9, changes, path)
                peer = peers.setdefault((KINDS[route], phase), run)
                same_work(peer, run)
            print("checked", count, route, flush=True)
    check_recording(project)
    stats = json.loads((project / "validate-2-plugin.json").read_bytes())["runs"][0]
    doc = json.loads((project / "prism-2-0.ir.json").read_bytes())
    step = next(s for s in doc["steps"] if s["op"] == "external")
    step["budgetBytes"] = stats["extensions.importedBytes"] + stats["extensions.persistentBytes"] - 1
    write(project / "Budget.ir.json", doc)
    invoke([o.checker, project / "Budget.ir.json"], reject="queue memory budget exceeded")
    for fault in range(1, 4):
        doc = json.loads((project / "prism-20-0.ir.json").read_bytes())
        doc["steps"][8]["config"] = [7, 2, fault]
        write(project / f"Cancel{fault}.ir.json", doc)
    invoke([o.host, "--cancel", project], log=project / "cancel.log")
    write(o.out / "ready.json", dict(project=str(project), host=sha(o.host), plain=sha(o.plain)))


def workload(root):
    files = [p for p in root.rglob("*") if p.is_file() and
             (p.suffix in (".dll", ".spv", ".slang", ".ts") or p.name == "pass.json" or
              p.name.endswith(".ir.json") and p.name[0].islower())]
    return {p.relative_to(root).as_posix(): sha(p) for p in sorted(files)}


def host_set(o):
    ready = json.loads((o.plans / "ready.json").read_bytes())
    check(ready["host"] == sha(o.host) and ready["plain"] == sha(o.plain), "revalidate the changed host")
    return Path(ready["project"]), {r: o.plain if r == "off" else o.before if r == "before" else o.host
                                   for r in KINDS}


def plain_reference(project, reference):
    """Prove the old executable's frozen v1 inputs match the new plain workload."""
    stamp = {}
    for count, seed in ((1, 0), (2, 0), (2, 13), (20, 0)):
        name = f"off-{count}-{seed}.ir.json"
        old_path = reference / name
        old = json.loads(old_path.read_bytes())
        new = json.loads((project / name).read_bytes())
        check(old.pop("version") == 1 and new.pop("version") == 2 and old == new,
              "plain workload differs across contracts", name)
        stamp[name] = sha(old_path)
        for step in old["steps"]:
            module = step["kernel"]["module"]
            shader = Path(".studio", "renderer", module + ".spv")
            check(sha(reference / shader) == module == sha(project / shader), "plain shader differs", module)
            stamp[shader.as_posix()] = module
    return stamp


def verify_controls(info):
    index, period, mask = (info.get("cpuIndex", -1), info.get("periodUs", 0), info.get("affinity", 0))
    check(all(type(v) is int for v in (index, period, mask)) and -1 <= index < 64 and
          0 <= period <= 12000 and 0 <= mask < 2**64 and
          (not mask or index < 0 or mask & (1 << index)) and type(info.get("disableImplicit", False)) is bool,
          "invalid timing controls")


def cpu_schedule(rounds, reverse):
    routes = list(KINDS)
    if reverse:
        routes.reverse()
    for turn in range(rounds):
        for count in (reversed(TARGETS) if reverse else TARGETS):
            for trial in range(2):
                for kind in (routes if not trial else reversed(routes)):
                    yield turn, count, trial, kind


def run_all(o):
    project, hosts = host_set(o)
    reference = o.before_plans.resolve()
    old_inputs = plain_reference(project, reference)
    plans = {route: reference if route == "before" else project for route in hosts}
    root = o.out
    root.mkdir(parents=True, exist_ok=False)
    check(o.rounds >= 2 and o.frames >= 30 and o.warm >= 6, "insufficient measurements")
    inputs = workload(project)
    tools = {k: sha(v) for k, v in hosts.items()}
    controls = dict(cpuIndex=o.cpu_index, periodUs=o.period_us, affinity=o.affinity, disableImplicit=o.disable_implicit)
    verify_controls(controls)
    if o.affinity:
        # This process and its children only. The user's CPU policy is unchanged.
        import ctypes
        set_mask = ctypes.WinDLL("kernel32", use_last_error=True).SetProcessAffinityMask
        set_mask.argtypes = (ctypes.c_void_p, ctypes.c_size_t)
        check(set_mask(-1, o.affinity), "invalid process affinity")
    info = dict(rounds=o.rounds, reverse=o.reverse, cpu=o.cpu, warm=o.warm, frames=o.frames,
                **controls, hosts=tools, project=str(project), inputs=inputs, beforeProject=str(reference), beforeInputs=old_inputs,
                columns=["activeNs", "waitNs", "wallNs", "latencyNs", "gpuMs", "externalMs"])
    write(root / "setup.json", info)
    routes = list(KINDS)
    if o.reverse:
        routes.reverse()
    jobs = []
    # Verify the frozen executable on these exact documents before timing.
    for count in TARGETS:
        doc = root / f"check-{count}-before.json"
        old = launch(o.before, reference, "before", count, "validate", 6, 9, 2 if count == 2 else 0, doc)
        same_work(old, json.loads((project / f"validate-{count}-off.json").read_bytes()))
        jobs.append((doc.name, sha(doc)))
    for turn, count, trial, kind in cpu_schedule(o.rounds, o.reverse):
        path = root / f"cpu-{turn}-{count}-{trial}-{kind}.json"
        launch(hosts[kind], plans[kind], kind, count, "measure", o.warm, o.frames, 0, path, o)
        jobs.append((path.name, sha(path)))
        if trial and kind == routes[0]:
            print("paired", turn, count, flush=True)
    for count in TARGETS:
        for kind in routes:
            path = root / f"gpu-{count}-{kind}.json"
            launch(hosts[kind], plans[kind], kind, count, "gpu", o.warm, o.frames, 0, path, o)
            jobs.append((path.name, sha(path)))
            if count == 2:
                path = root / f"replace-{kind}.json"
                launch(hosts[kind], plans[kind], kind, count, "measure", 6, 12, 6, path, o)
                jobs.append((path.name, sha(path)))
    check(old_inputs == plain_reference(project, reference) and inputs == workload(project)
          and tools == {k: sha(v) for k, v in hosts.items()}, "workload changed")
    write(root / "files.json", dict(jobs))
    verify(root)


def percentile(values, p):
    return sorted(values)[math.ceil(len(values)*p/100)-1]


def describe(values):
    return {f"p{p}": percentile(values, p) for p in (50, 95, 99)}


def process(data):
    r, = data["runs"]
    result = {}
    for col, points in enumerate(zip(*r["samples"])):
        values = [v * (1000 if col >= 4 else .001) for v in points]
        result.update({COLUMNS[col] + "_" + key: v for key, v in describe(values).items()})
        result[COLUMNS[col] + "_worst"] = max(values)
        result[COLUMNS[col] + "_over90Hz"] = sum(x > 1e6 / 90 for x in values)
    for field in ("planNs", "prepareNs", "firstNs", "releaseNs", "drainNs",
                  "extensions.loadNs", "extensions.createNs"):
        if field in r:
            result[field.removesuffix("Ns") + "Us"] = r[field] / 1000
    return result


def median_interval(values):
    """Exact two-sided sign-test interval for the median of independent paired rounds."""
    n = len(values)
    if n < 6:  # No finite two-sided 95% interval with fewer rounds.
        return None
    ordered = sorted(values)
    tail = rank = 0
    while 40 * (tail + math.comb(n, rank)) <= 2**n:
        tail += math.comb(n, rank)
        rank += 1
    return dict(low=ordered[rank-1], high=ordered[-rank], coverage=1-2*tail/2**n, rounds=n)


def counters(run):
    return {k: v for k, v in run.items() if k in WORK or
            k.startswith("extensions.") and k not in ("extensions.createNs", "extensions.loadNs")}


def verify(root):
    info = json.loads((root / "setup.json").read_bytes())
    files = json.loads((root / "files.json").read_bytes())
    check(type(info["rounds"]) is int and info["rounds"] >= 2 and info["warm"] >= 6 and
          info["frames"] >= 30 and type(info["reverse"]) is bool, "invalid study size or order")
    check(set(info["hosts"]) == KINDS.keys() and len({info["hosts"][k] for k in ("static", "dll", "cross", "plugin")}) == 1,
          "changed direct or plugin executable")
    verify_controls(info)
    check([name for name in files if name.startswith("cpu-")] ==
          [f"cpu-{t}-{n}-{r}-{k}.json" for t, n, r, k in cpu_schedule(info["rounds"], info["reverse"])],
          "wrong CPU trial order")
    examined = set()
    ident = {}
    summary = {}
    records = {}

    def fetch(name, route, count, phase="measure", replacements=0):
        path = root / (name + ".json")
        check(files[path.name] == sha(path), path, "changed")
        data = json.loads(path.read_bytes())
        actual = route if route != "before" else "off"
        check(data["route"] == actual and data["phase"] == phase and data["views"] == count and
              data["slots"] == 3 and len(data["runs"]) == replacements+1, "wrong case", path)
        check((data["warm"], data["frames"]) == ((6, 9) if phase == "validate" else
              (6, 12) if replacements else (info["warm"], info["frames"])), "wrong duration", path)
        for key, default in (("cpuIndex", -1), ("periodUs", 0)):
            check(data.get(key, default) == (default if phase == "validate" else info.get(key, default)),
                  "wrong timing control", key, path)
        for key in ("device", "driver", "luid", "api"):
            check(ident.setdefault(key, data[key]) == data[key], "wrong device", path)
        verify_run(data)
        examined.add(path.name)
        return data

    for n in TARGETS:
        fetch(f"check-{n}-before", "before", n, "validate", 2 if n == 2 else 0)
        times = {r: [] for r in KINDS}
        gpu = {k: fetch(f"gpu-{n}-{k}", k, n, "gpu") for k in KINDS}
        results = {}
        fixed = {}
        for turn in range(info["rounds"]):
            repeats = []
            for trial in range(2):
                batch = {k: fetch(f"cpu-{turn}-{n}-{trial}-{k}", k, n) for k in KINDS}
                for k, data in batch.items():
                    current = counters(data["runs"][0])
                    check(fixed.setdefault(k, current) == current, "work changed between repeats", n, k, turn, trial)
                for a, b in PAIRS.values():
                    same_work(batch[a], batch[b])
                repeats.append({k: process(data) for k, data in batch.items()})
            for k in KINDS:
                times[k].append([sample[k] for sample in repeats])
        for k in KINDS:
            data = times[k]
            med = {key: median(x[key] for row in data for x in row) for key in data[0][0]}
            total_frames = info["frames"] * 2 * info["rounds"]
            over = sum(x["wall_over90Hz"] for pair in data for x in pair)
            work = batch[k]["runs"][0]
            rec = dict(cpu=med, gpu=process(gpu[k]), frames=total_frames, wallOver90Hz=over,
                       wallWorstUs=max(x["wall_worst"] for pair in data for x in pair), totals=counters(work))
            if n == 2:
                epochs = fetch(f"replace-{k}", k, 2, replacements=6)["runs"][1:]
                rec["replacementUs"] = {field: describe([r[field]/1000 for r in epochs])
                                        for field in ("planNs", "prepareNs", "firstNs", "releaseNs")}
            results[k] = rec
        pairs = {}
        for category, (a, b) in PAIRS.items():
            same_work(gpu[a], gpu[b])
            rows = []
            for x, y in zip(times[a], times[b]):
                rows.append({key: (y[0][key]+y[1][key]-x[0][key]-x[1][key])/2 for key in x[0] if key in y[0]})
            deltas = {key: median(row[key] for row in rows) for key in rows[0]}
            noise = {key: [abs(row[0][key]-row[1][key]) for side in (a, b) for row in times[side]]
                     for key in ("active_p95", "wait_p95", "wall_p95", "latency_p95")}
            pair = dict(deltaUs={k: v for k, v in deltas.items() if not k.endswith("_over90Hz")}, active95ByRound=[row["active_p95"] for row in rows],
                        repeatMedianAbs={key: median(values) for key, values in noise.items()},
                        repeatP90={key: percentile(values, 90) for key, values in noise.items()},
                        gpu95DeltaUs=results[b]["gpu"]["gpu_p95"]-results[a]["gpu"]["gpu_p95"])
            pair["medianIntervalUs"] = median_interval(pair["active95ByRound"])
            # Estimate repeat drift using the same units as the paired
            # contrast. Never substitute an interval for raw repeat P90.
            pair["repeatIntervalsUs"] = {
                side: median_interval([y["active_p95"] - x["active_p95"] for x, y in times[side]])
                for side in (a, b)}
            if category in ("host", "external"):
                target = TARGETS[n]
                pair["targetUs"] = target
                pair["status"] = ("uncalibrated" if pair["repeatP90"]["active_p95"] >= target else
                                  "within" if deltas["active_p95"] < target else "review")
            print(category, n, "active p95 delta", round(deltas["active_p95"], 3),
                  "repeat p90", round(pair["repeatP90"]["active_p95"], 3), pair.get("status", "-"))
            pairs[category] = pair
        summary[n] = dict(routes=results, comparisons=pairs, passes=1 if n == 2 else n, ports=n*4)
        records[n] = times
    check(set(files) == examined, "unverified samples")
    write(root / "processes.json", records)
    result = dict(device=ident, count=len(examined), workloads=summary,
                  files=sha(root / "files.json"), setup=sha(root / "setup.json"))
    write(root / "verified.json", result)
    return info, result


def compare_orders(forward, reverse):
    first, a = forward
    second, b = reverse
    check(first["reverse"] is False and second["reverse"] is True, "expected forward then reverse")
    for key in ("hosts", "inputs", "beforeInputs", "warm", "frames", "rounds", "cpu", "columns"):
        check(first[key] == second[key], "different timing setup", key)
    for key in ("cpuIndex", "periodUs", "affinity", "disableImplicit"):
        check(first.get(key) == second.get(key), "different timing controls", key)
    check(a["device"] == b["device"] and a["count"] == b["count"], "different device or sample count")
    for n in TARGETS:
        left, right = (result["workloads"][n] for result in (a, b))
        for route in KINDS:
            totals = [work["routes"][route]["totals"] for work in (left, right)]
            check(totals[0] == totals[1], "different workload across orders", n, route)
        for route in ("host", "external"):
            statuses = [work["comparisons"][route]["status"] for work in (left, right)]
            print("paired budget", n, route, *statuses)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(required=True)
    for name in ("prepare", "run", "verify"):
        cli = sub.add_parser(name)
        cli.add_argument("--out", type=Path, required=True)
        cli.set_defaults(action=name)
        if name == "verify":
            cli.add_argument("--reverse-out", type=Path,
                             help="also verify the opposite order and compare host, input and workload identities")
        else:
            for key in ("host", "plain"):
                cli.add_argument("--" + key, type=Path, required=True)
        if name == "prepare":
            cli.add_argument("--node", required=True)
            for key in ("single", "prism", "checker"):
                cli.add_argument("--" + key, type=Path, required=True)
        elif name == "run":
            cli.add_argument("--before", type=Path, required=True)
            cli.add_argument("--before-plans", type=Path, required=True,
                             help="frozen v1 plain graphs and their original shader store")
            cli.add_argument("--plans", type=Path, required=True)
            cli.add_argument("--cpu", required=True)
            cli.add_argument("--rounds", type=int, default=6)
            cli.add_argument("--warm", type=int, default=90)
            cli.add_argument("--frames", type=int, default=720)
            cli.add_argument("--reverse", action="store_true")
            cli.add_argument("--cpu-index", type=int, default=-1, help="pin the submitting thread on Windows")
            cli.add_argument("--affinity", type=lambda value: int(value, 0), default=0, help="Windows process CPU mask")
            cli.add_argument("--period-us", type=int, default=0, help="minimum interval between launches, zero for throughput")
            cli.add_argument("--disable-implicit", action="store_true", help="exclude implicit Vulkan layers during timing")
    o = p.parse_args()
    o.out = o.out.resolve()
    if o.action == "verify":
        forward = verify(o.out)
        if o.reverse_out:
            compare_orders(forward, verify(o.reverse_out.resolve()))
        return
    sdk = str(Path(os.environ["VULKAN_SDK"]) / "Bin")
    os.environ["PATH"] = sdk + os.pathsep + os.environ["PATH"]
    os.environ["VK_ADD_LAYER_PATH"] = sdk
    if o.action == "prepare":
        prepare(o)
    else:
        run_all(o)


if __name__ == "__main__":
    main()
