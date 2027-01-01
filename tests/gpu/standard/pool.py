"""Validate and measure graph lifetime reuse with identical stereo plans and two native builds."""
import argparse
from copy import deepcopy
import json
import math
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE.parent))
from paired import calls, compare, digest, dump, execute, quantiles, require, samples, schedule

SHAPES = dict(small=(80, 48), stereo=(1920, 1080))
FIELDS = dict(time=("frame_ms", "record_ms", "wait_ms"), ticks=("gpu_ms",))


def compile_case(node, admit, out):
    plan = out / "small.ir.json"
    args = [node, ROOT / "authoring/build.mjs", "--renderer", HERE / "Pool.ts",
            "--shaders", HERE / "shaders.json", "--out", plan]
    subprocess.run(args, cwd=out, timeout=120, check=True)
    subprocess.run(args[:3] + ["--verify", plan], cwd=out, timeout=90, check=True)
    doc = json.loads(plan.read_text(encoding="utf8"))
    require(len(doc["steps"]) == 14, "Unexpected stereo workload")
    orig = doc["steps"]
    for name in ("overlap", "samePass", "initial", "published", "unwritten", "partial", "unloaded"):
        data = deepcopy(doc)
        jobs = data["steps"]
        if name == "overlap":
            # Interleave both copy chains and both complete stereo exposures.
            data["steps"] = [orig[i] for i in (0, 2, 1, 3, 4, 9, 5, 10, 6, 11, 7, 12, 8, 13)]
        elif name == "samePass":
            c = deepcopy(data["resources"][1])
            c["name"] = "c"
            data["resources"].append(c)
            move = deepcopy(jobs[3])
            move["name"] = "move"
            move["target"]["index"] = jobs[3]["source"]["index"] = len(data["resources"]) - 1
            jobs.insert(3, move)
        elif name == "initial":
            data["resources"][1]["initial"] = [97, 99, 101, 103]
        elif name == "published":
            for resource in ("a", "front.eye.color"):
                i, = [j for j, r in enumerate(data["resources"]) if r["name"] == resource]
                data["outputs"].append(dict(name=resource, readback=False, view=dict(
                    index=i, first=0, count=16 if resource == "a" else 2, mip=0)))
        elif name == "unwritten":
            jobs.pop(2)
        elif name == "partial":
            jobs[2]["source"]["count"] = jobs[2]["target"]["count"] = 8
        else:
            jobs[11]["colors"][0]["load"] = "load"
        path = out / (name + ".ir.json")
        dump(path, data)
        if name in ("unwritten", "partial", "unloaded"):
            result = subprocess.run([admit, "--check", path], text=True, stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, timeout=20)
            (out / (name + ".log")).write_text(result.stdout, encoding="utf8")
            require(result.returncode == 1 and "uninitialized read" in result.stdout, "Bad rejection", name, result)
    large = deepcopy(doc)
    for r in large["resources"]:
        if r["format"] != "buffer" and [r["width"], r["height"]] == list(SHAPES["small"]):
            r["width"], r["height"] = SHAPES["stereo"]
    dump(out / "stereo.ir.json", large)


def api_calls(folder, costs):
    actual = calls(folder)
    n = costs["submissions"]
    require(actual["vkQueueSubmit2"] == actual["vkWaitSemaphores"] == n and
            actual["vkCmdDraw"] + actual["vkCmdDrawIndexed"] == costs["draws"] == n * 10 and
            actual["vkCmdBeginRendering"] == actual["vkCmdEndRendering"] == n * 10 and
            actual["vkDestroyBuffer"] == actual["vkCreateBuffer"] and
            actual["vkDestroyImage"] == actual["vkCreateImage"] and not actual["vkCmdWriteTimestamp2"],
            "Unexpected driver traffic", folder)
    return actual


def launch(exe, inputs, name, kind, folder, warm=3, frames=6):
    plan = inputs / (name + ".ir.json")
    text = execute([exe, plan, kind, folder, str(warm), str(frames)], folder, kind)
    require(text, "Unavailable renderer", exe)
    device, = [s.split(" validation=")[0] for s in text.splitlines() if s.startswith("device=")]
    line, = [s for s in text.splitlines() if s.startswith("pool ")]
    costs = {key: int(value) for key, value in (s.split("=") for s in line.split()[1:])}
    info = dict(device=device, costs=costs)
    n = 6 if kind == "verify" else warm + frames
    require(costs["slots"] == 3 and costs["submissions"] == n and costs["draws"] == 10 * n and
            costs["copies"] == (4 + int(name == "samePass")) * n, "Unexpected work", name, costs)
    if kind == "verify":
        info["pixels"] = digest(folder / "pixels.bin")
    elif kind == "api":
        info["calls"] = api_calls(folder, costs)
    else:
        data = samples(folder, warm, frames)
        require(all((0 < r["gpu_ms"] <= 120000) if kind == "ticks" else r["gpu_ms"] == 0 for r in data),
                "Unexpected query path or duration longer than process timeout", folder)
        info["metrics"] = quantiles(data, FIELDS[kind])
        info["table"] = digest(folder / "samples.csv")
    return info


def controls(candidate, inputs, out):
    result = {}
    # An initialized mutable buffer has a distinct slot and an upload view.
    for name, delta in dict(small=0, overlap=7, samePass=1, initial=2, published=2).items():
        item = launch(candidate, inputs, name, "verify", out / "controls" / name)
        result[name] = item
        require(item["pixels"] == result["small"]["pixels"], "Logical images changed", name)
        require(item["costs"]["resources"] == result["small"]["costs"]["resources"] + delta,
                "Incorrect allocation grouping", name, item)
    print("Checked initial reads, live ranges, published outputs and delayed slot reuse", flush=True)
    return result


def equivalent(a, b):
    require(a["device"] == b["device"], "Device changed")
    left, right = a["costs"], b["costs"]
    fixed = ("passes", "slots", "submissions", "tasks", "batches", "uploadBytes", "readbackBytes", "pipelines",
             "descriptors", "draws", "copies")
    require(all(left[k] == right[k] for k in fixed), "Changed workload", left, right)
    require(left["resources"] - right["resources"] == 7 and
            left["allocations"] - right["allocations"] == 21 and
            left["peakBytes"] > right["peakBytes"], "Lost lifetime reuse", left, right)


def verify(binaries, inputs, out, api):
    doc = dict(binaries={k: digest(v) for k, v in binaries.items()}, inputs={}, verify={}, api={})
    doc["controls"] = controls(binaries["candidate"], inputs, out)
    if api:
        require("base" in binaries, "Provide --baseline")
        for name in SHAPES:
            doc["inputs"][name] = digest(inputs / (name + ".ir.json"))
            for kind in ("verify", "api"):
                group = doc[kind][name] = {}
                for key, exe in binaries.items():
                    if kind == "verify" and name == "small" and key == "candidate":
                        group[key] = doc["controls"]["small"]
                    else:
                        group[key] = launch(exe, inputs, name, kind, out / kind / name / key)
                a, b = group["base"], group["candidate"]
                equivalent(a, b)
                if kind == "verify":
                    require(a["pixels"] == b["pixels"], "Different stereo images", name)
                else:
                    for k, delta in [("vkCreateBuffer", 3), ("vkCreateImage", 18)]:
                        require(a["calls"][k] - b["calls"][k] == delta, "Unexpected creation count", k)
                print(name, kind, "peak", a["costs"]["peakBytes"], b["costs"]["peakBytes"], flush=True)
    dump(out / "verification.json", doc)


def validate(doc, binaries, inputs):
    require(doc["binaries"] == {k: digest(v) for k, v in binaries.items()}, "Executable changed")
    root = inputs.parent
    require(set(doc["controls"]) == {"small", "overlap", "samePass", "initial", "published"},
            "Missing pool control")
    for name, item in doc["controls"].items():
        require(digest(root / "controls" / name / "pixels.bin") == item["pixels"]
                == doc["controls"]["small"]["pixels"], "Control image changed", name)
    for name in SHAPES:
        require(digest(inputs / (name + ".ir.json")) == doc["inputs"][name], "Plan changed")
        for key in binaries:
            check = root / "verify" / name / key
            if name == "small" and key == "candidate":
                check = root / "controls/small"
            require(digest(check / "pixels.bin") == doc["verify"][name][key]["pixels"]
                    == doc["verify"][name]["base"]["pixels"], "Images changed")
            item = doc["api"][name][key]
            require(api_calls(root / "api" / name / key, item["costs"]) == item["calls"], "Driver trace changed")


def order(doc):
    return schedule([(name + "-" + mode, "base", "candidate") for name in SHAPES for mode in FIELDS], doc["pairs"])


def summarize(out):
    doc = json.loads((out / "measurements.json").read_text(encoding="utf8"))
    groups = {mode: [] for mode in FIELDS}
    tails = {}
    for step, record in zip(order(doc), doc["runs"], strict=True):
        require(step == (record["case"], record["turn"], record["role"], record["exe"]), "Changed process order")
        name, kind = record["case"].split("-")
        folder = out / record["folder"]
        rows = samples(folder, doc["warmup"], doc["frames"])
        require(digest(folder / "samples.csv") == record["table"] and
                quantiles(rows, FIELDS[kind]) == record["metrics"],
                "Changed measurements", folder)
        values = sorted(r[FIELDS[kind][0]] for r in rows)
        group = tails.setdefault(record["case"], {})
        for role in (record["role"], "all"):
            item = group.setdefault(role, dict(maxP99=0, worst=0, overBudget=0, overReserve=0, samples=0))
            item["maxP99"] = max(item["maxP99"], values[math.ceil(.99 * len(values)) - 1])
            item["worst"] = max(item["worst"], values[-1])
            item["overBudget"] += sum(v > 1000 / 90 for v in values)
            item["overReserve"] += sum(v > 700 / 90 for v in values)
            item["samples"] += len(values)
        groups[kind].append(record)
    result = {}
    for kind in groups:
        result.update(compare(groups[kind], FIELDS[kind]))
    dump(out / "summary.json", dict(processes=len(doc["runs"]), frames=len(doc["runs"]) * doc["frames"],
                                    comparisons=result, tails=tails))
    for label, item in result.items():
        print(label, item.get("frame_ms_p95", item.get("gpu_ms_p95")))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    for key in ("node", "admit", "baseline", "exe", "verified", "out"):
        ap.add_argument("--" + key, type=Path, required=key == "out")
    mode = ap.add_mutually_exclusive_group()
    for key in ("api", "measure", "summarize"):
        mode.add_argument("--" + key, action="store_true")
    ap.add_argument("--pairs", type=int, default=6)
    ap.add_argument("--frames", type=int, default=60)
    ap.add_argument("--warmup", type=int, default=15)
    a = ap.parse_args()
    out = a.out.resolve()
    if a.summarize:
        summarize(out)
        return
    binaries = dict(candidate=a.exe.resolve(strict=True))
    if a.baseline:
        binaries["base"] = a.baseline.resolve(strict=True)
    if not a.measure:
        inputs = out / "inputs"
        inputs.mkdir(parents=True, exist_ok=True)
        compile_case(a.node, a.admit.resolve(strict=True), inputs)
        verify(binaries, inputs, out, a.api)
        return
    require(a.pairs > 0 and a.pairs % 6 == 0 and a.frames >= 20 and a.warmup >= 3, "Invalid schedule")
    source = a.verified.resolve(strict=True)
    inputs = source / "inputs"
    doc = json.loads((source / "verification.json").read_text(encoding="utf8"))
    validate(doc, binaries, inputs)
    doc.update(frames=a.frames, warmup=a.warmup, pairs=a.pairs, source=str(source), runs=[])
    out.mkdir(parents=True)
    for i, (label, turn, role, key) in enumerate(order(doc)):
        name, kind = label.split("-")
        folder = out / f"{i:03}-{label}-{turn:02}-{role}"
        item = launch(binaries[key], inputs, name, kind, folder, a.warmup, a.frames)
        require(item["device"] == doc["api"][name][key]["device"], "Device changed")
        for k in ("resources", "tasks", "allocations", "peakBytes", "bufferBarriers", "imageBarriers"):
            require(item["costs"][k] == doc["api"][name][key]["costs"][k], "Allocation plan changed", k)
        doc["runs"].append(dict(item, case=label, turn=turn, role=role, exe=key, folder=folder.name))
        if i % 12 == 11:
            print("Measured", i + 1, flush=True)
    validate(doc, binaries, inputs)
    dump(out / "measurements.json", doc)
    summarize(out)


if __name__ == "__main__":
    main()
