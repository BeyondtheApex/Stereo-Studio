"""Counterbalanced standard rendering, visibility, streaming, AS and trace checks."""
import argparse
import json
import math
from pathlib import Path
import re
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(HERE.parents[1]))
from paired import calls, compare, digest, dump, execute, quantiles, require, runtime, samples, schedule


ROUTES = dict(static=("indexed", "static", "sparse"), keep=("indexed", "keep", "sparse"),
              moving=("indexed", "moving", "sparse"), update=("indexed", "update", "sparse"),
              full=("indexed", "update", "full"), direct=("direct", "update", "sparse"),
              peer=("indexed", "update", "peer"), compat=("indexed", "update", "v13"))
CASES = (("reuse", "static", "keep"), ("refit", "moving", "update"), ("pages", "full", "update"),
         ("tables", "direct", "update"), ("async", "update", "peer"), ("api", "compat", "update"))
FIELDS = dict(time=("frame_ms", "wait_ms", "submit_ms"), ticks=("render_ms", "shape_ms", "paint_ms"))
IMAGES = re.compile(r"^image (\d+) ([a-f0-9]{64})$", re.M)
CONTROLS = ("noRays", "noIndex", "queryOnly", "traceOnly")


def compile_programs(node, inputs, plans, prepared):
    inputs.mkdir(exist_ok=True, parents=True)
    invoke = [node, ROOT / "authoring/build.mjs", "--renderer"]
    if prepared:
        shutil.copytree(prepared / ".studio", inputs / ".studio", dirs_exist_ok=True)
    for name in plans.values():
        dest = inputs / (name + ".ir.json")
        if prepared:
            shutil.copy2(prepared / dest.name, dest)
        else:
            subprocess.run([*invoke, HERE / (name + ".ts"), "--shaders", HERE / "shaders.json", "--out", dest],
                           check=True, timeout=150, cwd=inputs)
        subprocess.run([*invoke, "--verify", dest], check=True, timeout=45, cwd=inputs)


def artifacts(root):
    return {p.relative_to(root).as_posix(): digest(p) for p in sorted(root.rglob("*")) if p.is_file()}


def command_counts(folder, c):
    seen = calls(folder)
    n = c["frames"]
    expected = dict(vkCmdBuildAccelerationStructuresKHR=2*(c["builds"] + c["updates"]),
                    vkCmdTraceRaysKHR=n, vkCreateRayTracingPipelinesKHR=1, vkQueueSubmit2=c["submits"],
                    vkCmdCopyBufferToImage=c["pages"], vkCmdCopyImageToBuffer=0, vkCmdWriteTimestamp2=0,
                    vkCmdDrawIndirect=c["guard"], vkCmdDraw=n*2, vkCmdDispatch=c["computes"] + c["guard"],
                    vkCmdBeginRendering=c["draws"], vkCmdEndRendering=c["draws"],
                    vkWaitSemaphores=n*(1+c["async"]),
                    vkQueueWaitIdle=0, vkDeviceWaitIdle=1)
    require(all(seen[k] == v for k, v in expected.items()), "Unexpected device traffic", folder,
            {k: (seen[k], v) for k, v in expected.items() if seen[k] != v})
    return seen


def check_waits(exe, dest, folder, key):
    # A second timeline needs a zero-timeout retirement poll. The graphics
    # queue already has the consumed point cached after the display wait.
    folder.mkdir(exist_ok=True, parents=True)
    env = runtime("time")
    env["STUDIO_SUBMISSION_TRACE"] = "1"
    args = [exe, dest, "update", ROUTES[key][2], "time", folder, "3", "4"]
    log = folder / "run.log"
    with log.open("wb") as trace:
        subprocess.run(args, env=env, cwd=folder, stdout=trace, stderr=subprocess.STDOUT, timeout=40, check=True)
    return wait_receipt(log, key)


def wait_receipt(log, key):
    text = log.read_text(encoding="utf8", errors="replace")
    signals = re.findall(r"^gpu_submit .*?source=renderer .*? waits=(\d+) .*?result=0 ", text, re.M)
    waits = re.findall(r"^gpu_wait .*? timeout_ns=(\d+) .*?result=0", text, re.M)
    peer = int(key == "peer")
    require(signals == [str(peer)]*7 and waits == (["10000000000"] + ["0"]*peer)*7,
            "Wrong display wait or additional blocking call", key, signals, waits)
    return dict(displayWaits=7, polls=7*peer, queueDependencies=7*peer, log=digest(log))


def metrics(rows, kind, key):
    fields = FIELDS[kind]
    stats = quantiles(rows, fields)
    for name in fields:
        values = sorted(x[name] for x in rows)
        stats[name].update(p99=values[math.ceil(.99*len(values))-1], worst=values[-1],
                           overReserve=sum(x > 700/90 for x in values), overBudget=sum(x > 1000/90 for x in values))
    for r in rows:
        for f in FIELDS["ticks"]:
            if kind == "ticks" and (key != "keep" or f != "shape_ms"):
                require(0 < r[f] <= 120000, "Invalid GPU time", key, f, r)
            else:
                require(r[f] == 0, "Unexpected time", key, f, r)
    return stats


def launch(exe, inputs, plans, key, mode, folder, warm, frames):
    plan, motion, route = ROUTES[key]
    dest = inputs / (plans[plan] + ".ir.json")
    args = [exe, dest, motion, route, mode, folder, str(warm), str(frames)]
    text = execute(args, folder, mode)
    if text is None:
        return None
    return read_stage(plans, key, mode, folder, warm, frames, text)


def read_stage(plans, key, mode, folder, warm, frames, text=None, rows=None):
    if text is None:
        text = (folder / "run.log").read_text(encoding="utf8", errors="replace")
    plan, motion, route = ROUTES[key]
    require("validation=" + str(int(mode == "verify")) in text, "Wrong layer mode", folder)
    device, = [x.split(" validation=")[0] for x in text.splitlines() if x.startswith("device=")]
    expected_api = "Vulkan=1.3" if route == "v13" else "Vulkan=1.4"
    require(expected_api in device.split(), "Unexpected Vulkan version", key, device)
    line, = [x for x in text.splitlines() if x.startswith("stage ")]
    c = {k: int(v) for k, v in (x.split("=") for x in line.split()[1:])}
    large, n = plans["indexed"] == "Indexed", warm + frames
    batches = 16 if plan == "direct" else 1
    width, height = (1920, 1080) if large else (384, 216)
    operations = 3 if key == "keep" else n
    changed = n * 16 if route == "full" else 16 + n - 1
    expected = dict(frames=n, width=width, height=height, indexed=int(plan == "indexed"),
                    draws=(batches+2)*n, computes=(17 if plan == "direct" else 4)*n, guard=batches*n, traces=n,
                    submits=n*2+operations, builds=3 if motion in ("keep", "update") else n,
                    updates=n-3 if motion == "update" else 0, reused=n-operations,
                    pages=changed, uploaded=changed*64*64*4, geometryUpload=operations*(6*64+2304*64),
                    readback=width*height*8*n if mode == "verify" else 0)
    expected["async"] = int(key == "peer")
    require(all(c[k] == v for k, v in expected.items()), "Workload changed", key, c, expected)
    result = dict(device=device, costs=c)
    if mode == "verify":
        pixels = IMAGES.findall(text)
        require([int(i) for i, _ in pixels] == list(range(n)), "Incomplete image sequence", key)
        result["pixels"] = [digest for i, digest in pixels]
    elif mode == "api":
        result["calls"] = command_counts(folder, c)
    else:
        result["metrics"] = metrics(rows if rows is not None else samples(folder, warm, frames), mode, key)
        result["table"] = digest(folder / "samples.csv")
    return result


def resize_proof(text, pixels):
    require("resize previous=2 current=1 rejected=3" in text, "Failed gated texture change")
    require("textures slots=2 publications=3 busy=2 canceled=1" in text, "Missing publication checks")
    images = [list(pair) for pair in IMAGES.findall(text)]
    require(images == [[str(k), pixels[k]] for k in (0, 1, 0, 0)], "Resize changed submitted images")
    return images


def rejected(text, mode):
    require("validation=1" in text, "Missing validation for capability control", mode)
    line, = [x for x in text.splitlines() if x.startswith("rejected " + mode + " ")]
    return line


def verify(exe, inputs, plans, out, api):
    doc = dict(binary=digest(exe), plans=plans, verify={}, api={}, controls={}, skipped=[])
    path = inputs / (plans["indexed"] + ".ir.json")
    for mode in CONTROLS:
        args = [exe, path, "update", "sparse", mode, out, "3", "15"]
        text = execute(args, out / mode, "verify")
        line = rejected(text, mode)
        doc["controls"][mode] = line
        print(line, flush=True)
    for key in ROUTES:
        report = launch(exe, inputs, plans, key, "verify", out / "verify" / key, 3, 15)
        if report is None:
            if key in ("compat", "peer"):
                doc["skipped"].append(key)
                continue
            print("Device lacks required joint features", key)
            sys.exit(77)
        doc["verify"][key] = report
        print("Verified", key, report["costs"]["readback"], flush=True)
    for label, a, b in CASES:
        if a in doc["verify"] and b in doc["verify"]:
            require(doc["verify"][a]["pixels"] == doc["verify"][b]["pixels"], "Visual mismatch", label)
    large = inputs / (plans["resize"] + ".ir.json")
    text = execute([exe, path, "update", "sparse", "resize", large, "3", "15"], out / "resize", "verify")
    doc["resize"] = resize_proof(text, doc["verify"]["update"]["pixels"])
    if api:
        doc["waits"] = {key: check_waits(exe, path, out / "wait" / key, key)
                        for key in ("update", "peer") if key in doc["verify"]}
        for key in doc["verify"]:
            report = launch(exe, inputs, plans, key, "api", out / "api" / key, 48, 12)
            require(report and report["device"] == doc["verify"][key]["device"], "API device changed")
            doc["api"][key] = report
            print("API", key, report["costs"], flush=True)
    doc["artifacts"] = artifacts(inputs)
    check_versions(doc)
    dump(out / "verification.json", doc)


def check_versions(doc):
    # Only the requested API version may differ in this same-graph control.
    # The separate host-copy experiment intentionally calls different symbols.
    for group in ("verify", "api"):
        if "compat" not in doc[group]:
            continue
        low, high = (doc[group][key] for key in ("compat", "update"))
        require("Vulkan=1.3" in low["device"].split() and "Vulkan=1.4" in high["device"].split(),
                "Missing Vulkan version control", group)
        require(dict(low, device=low["device"].replace("Vulkan=1.3", "Vulkan=1.4")) == high,
                "Vulkan controls differ beyond the version", group)


def schedule_for(doc):
    variants = CASES
    if "reference" in doc:
        variants = (("sparse", "update", "update"), ("dense", "full", "full"))
    cases = [(name + "-" + kind, a, b) for name, a, b in variants
             if a in doc["api"] and b in doc["api"] for kind in FIELDS]
    return schedule(cases, doc["pairs"])


def compare_builds(doc, root, exe):
    old = json.loads((root / "verification.json").read_bytes())
    validate(old, exe, root / "inputs")
    require(old["binary"] != doc["binary"] and {"update", "full"} <= doc["api"].keys(),
            "Need two builds with sparse and dense publications")
    for field in ("api", "verify", "plans", "artifacts", "controls", "skipped"):
        require(old[field] == doc[field], "Different workload, outputs or API calls", field)
    def waits(proof):
        return {key: {k:v for k,v in result.items() if k != "log"} for key,result in proof["waits"].items()}
    require(waits(old) == waits(doc) and old["resize"] == doc["resize"], "Changed resize or waits")
    return dict(source=str(root), binary=old["binary"], verification=digest(root / "verification.json"))


def check_routes(doc):
    require(set(doc["skipped"]) <= {"compat", "peer"} and
            doc["api"].keys() == doc["verify"].keys() == ROUTES.keys() - set(doc["skipped"]),
            "Missing API controls")
    require(set(doc["controls"]) == set(CONTROLS), "Missing capability controls")
    require(doc["plans"] == dict(indexed="Indexed", direct="Direct", resize="Wider"), "Wrong workload")
    check_versions(doc)


def validate(doc, exe, inputs):
    require(doc["binary"] == digest(exe) and doc["artifacts"] == artifacts(inputs), "Inputs changed")
    check_routes(doc)
    root = inputs.parent
    controls = {mode: rejected((root / mode / "run.log").read_text(encoding="utf8", errors="replace"), mode)
                for mode in CONTROLS}
    require(doc["controls"] == controls, "Changed capability controls")
    log = (root / "resize/run.log").read_text(encoding="utf8")
    require(doc["resize"] == resize_proof(log, doc["verify"]["update"]["pixels"]), "Resize report changed")
    require(set(doc["waits"]) == {"peer", "update"} & set(doc["verify"]), "Missing wait trace")
    for key, item in doc["waits"].items():
        require(wait_receipt(inputs.parent / "wait" / key / "run.log", key) == item, "Wait trace changed")
    for key, item in doc["api"].items():
        require(read_stage(doc["plans"], key, "api", root / "api" / key, 48, 12) == item,
                "Changed API workload", key)
        require(read_stage(doc["plans"], key, "verify", root / "verify" / key, 3, 15) == doc["verify"][key]
                and item["device"] == doc["verify"][key]["device"], "Changed verification", key)
    for label, a, b in CASES:
        if a in doc["api"] and b in doc["api"]:
            require(doc["verify"][a]["pixels"] == doc["verify"][b]["pixels"], "Visual mismatch", label)


def replay_samples(out, doc):
    groups = {k: [] for k in FIELDS}
    steady = {}
    serial = []
    check_routes(doc)
    require(doc["pairs"] >= 6 and doc["pairs"] % 6 == 0 and doc["frames"] >= 60 and doc["warmup"] >= 48,
            "Short run")
    for i, (expected, sample) in enumerate(zip(schedule_for(doc), doc["runs"], strict=True)):
        require(expected == (sample["case"], sample["turn"], sample["role"], sample["key"]), "Changed order")
        label, turn, role, key = expected
        require(sample["folder"] == f"{i:03}-{label}-{turn:02}-{role}", "Reused or wrong process", expected)
        if "reference" in doc:
            build = doc if sample["role"] == "candidate" else doc["reference"]
            require(sample["binary"] == build["binary"], "Changed paired binary")
        _, kind = label.split("-")
        folder = out / sample["folder"]
        data = samples(folder, doc["warmup"], doc["frames"])
        result = read_stage(doc["plans"], key, kind, folder, doc["warmup"], doc["frames"], rows=data)
        require(result["device"] == doc["api"][key]["device"] and all(sample[k] == v for k, v in result.items()),
                "Changed raw measurements", folder)
        groups[kind].append(sample)
        # Sequential work spans share a queue. Add matched intervals before
        # computing any percentile. A peer queue can overlap and stays out.
        if kind == "ticks" and sample["case"] != "async-ticks":
            require(sample["costs"]["async"] == 0, "Cannot add concurrent GPU spans")
            values = sorted(sum(row[k] for k in FIELDS["ticks"]) for row in data)
            totals = quantiles([dict(work_ms=x) for x in values], ["work_ms"])
            totals["work_ms"]["p99"] = values[math.ceil(.99*len(values))-1]
            serial.append(dict(sample, metrics=totals))
        require(steady.setdefault(key, sample["costs"]) == sample["costs"], "Changed allocation or work", key)
    if "compat" in steady:
        require(steady["compat"] == steady["update"], "Changed work between Vulkan versions")
    return groups, serial, steady


def summary(doc, groups, serial, steady):
    comparisons = {}
    for kind, records in groups.items():
        comparisons.update(compare(records, FIELDS[kind], ("p50", "p95", "p99")))
    for label, item in comparisons.items():
        field = "frame_ms" if label.endswith("-time") else "render_ms"
        tails = [x["metrics"][field] for x in doc["runs"] if x["case"] == label]
        item["tail"] = dict(maxP99=max(x["p99"] for x in tails), worst=max(x["worst"] for x in tails),
                            overBudget=sum(x["overBudget"] for x in tails), overReserve=sum(x["overReserve"] for x in tails))
    return dict(processes=len(doc["runs"]), frames=len(doc["runs"]) * doc["frames"],
                work=steady, comparisons=comparisons, unavailable=doc["skipped"],
                serialGpu=compare(serial, ["work_ms"], ("p50", "p95", "p99")))


def summarize(out):
    doc = json.loads((out / "measurements.json").read_bytes())
    report = summary(doc, *replay_samples(out, doc))
    for label, item in report["comparisons"].items():
        field = "frame_ms" if label.endswith("-time") else "render_ms"
        print(label, item[field + "_p95"], item["tail"])
    dump(out / "summary.json", report)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ("node", "exe", "out", "prepared", "verified"):
        p.add_argument("--" + name, type=Path, required=name == "out")
    p.add_argument("--base-exe", type=Path)
    p.add_argument("--base-verified", type=Path)
    mode = p.add_mutually_exclusive_group()
    for name in ("api", "measure", "summarize"):
        mode.add_argument("--" + name, action="store_true")
    p.add_argument("--pairs", type=int, default=6)
    p.add_argument("--warmup", type=int, default=48)
    p.add_argument("--frames", type=int, default=120)
    a = p.parse_args()
    out = a.out.resolve()
    if a.summarize:
        summarize(out)
        return
    exe = a.exe.resolve(strict=True)
    if not a.measure:
        plans = dict(indexed="Indexed", direct="Direct", resize="Wider") if a.api else dict(
            indexed="Preview", direct="Reference", resize="Resize")
        inputs = out / "inputs"
        compile_programs(a.node, inputs, plans, a.prepared)
        verify(exe, inputs, plans, out, a.api)
        return
    require(a.pairs >= 6 and a.pairs % 6 == 0 and a.frames >= 60 and a.warmup >= 48, "Short run")
    root = a.verified.resolve(strict=True)
    inputs = root / "inputs"
    doc = json.loads((root / "verification.json").read_bytes())
    validate(doc, exe, inputs)
    if a.base_exe or a.base_verified:
        require(a.base_exe and a.base_verified, "Need both a reference executable and its proof")
        base = a.base_exe.resolve(strict=True)
        before = a.base_verified.resolve(strict=True)
        doc["reference"] = compare_builds(doc, before, base)
    doc.update(source=str(root), frames=a.frames, warmup=a.warmup, pairs=a.pairs, runs=[])
    out.mkdir(parents=True)
    for i, (label, turn, role, key) in enumerate(schedule_for(doc)):
        _, kind = label.split("-")
        folder = out / f"{i:03}-{label}-{turn:02}-{role}"
        reference = "reference" in doc and role != "candidate"
        result = launch(base if reference else exe, inputs, doc["plans"], key, kind, folder, a.warmup, a.frames)
        require(result and result["device"] == doc["api"][key]["device"], "Device changed", key)
        if "reference" in doc:
            result["binary"] = doc["reference"]["binary"] if reference else doc["binary"]
        doc["runs"].append(dict(result, case=label, turn=turn, role=role, key=key, folder=folder.name))
        if i % 12 == 11:
            print("Measured", i + 1, flush=True)
    dump(out / "measurements.json", doc)
    validate(doc, exe, inputs)
    if "reference" in doc:
        require(compare_builds(doc, before, base) == doc["reference"], "Changed reference proof")
    summarize(out)


if __name__ == "__main__":
    main()
