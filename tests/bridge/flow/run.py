"""Independent ECS source, device-generated workload and stereo output on one submit."""
import argparse
from copy import deepcopy
import json
import math
from pathlib import Path
import re
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(ROOT / "tests/gpu"))
from paired import calls, compare, digest, dump, execute, quantiles, require, samples, schedule
from clocks import exercise

FIELDS = dict(time=("frame_ms", "wait_ms", "logic_ms", "bind_ms", "record_ms"), ticks=("gpu_ms",))
ROUTES = ("direct", "indirect")
PHASES = ("sparse", "dense")


def compile_cases(node, admit, inputs):
    inputs.mkdir(parents=True, exist_ok=True)
    build = [node, ROOT / "authoring/build.mjs"]
    def run(args, negative=False):
        p = subprocess.run(args, cwd=inputs, text=True, encoding="utf8", errors="replace",
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=75)
        require(p.returncode == int(negative), args, p.stdout[-1200:])
        return p.stdout
    for name, capacity in (("Small", 67), ("Large", 4097)):
        graph = inputs / (name + ".ir.json")
        world = inputs / (name + "World.ir.json")
        args = build + ["--renderer", HERE / (name + ".ts"), "--shaders", HERE / "shaders.json", "--out", graph]
        run(args)
        run(args + ["--check"])
        run(build + ["--renderer", "--verify", graph])
        run(build + ["--runtime", HERE / (name + "World.ts"), "--out", world])
        run(build + ["--runtime", "--verify", world])
        data = json.loads(graph.read_bytes())
        require(len(data["steps"]) == 4 and data["steps"][2]["groups"] == [math.ceil(capacity / 64), 1, 1]
                and data["steps"][3]["instances"] == capacity and data["steps"][3]["mask"] == 3,
                "Missing reflected one-dimensional limit or multiview draw")
        run([admit, "--check", graph])
        # The control runs the same entries over the entire reserved capacity.
        # Shader-visible data and all guards inside each entry remain unchanged.
        direct = deepcopy(data)
        for i in (2, 3):
            del direct["steps"][i]["indirect"]
        control = inputs / (name + "Direct.ir.json")
        dump(control, direct)
        run([admit, "--check", control])
        if name == "Small":
            bad = json.loads(world.read_bytes())
            bad["columns"][0]["capacity"] = 1
            dump(inputs / "BadWorld.ir.json", bad)
            for problem in ("zero", "range", "stride", "command"):
                broken = deepcopy(data)
                if problem == "zero":
                    broken["steps"][2]["groups"][0] = 0
                elif problem == "range":
                    broken["resources"][0]["width"] -= 16
                elif problem == "stride":
                    row, = [a for a in broken["steps"][2]["kernel"]["args"] if a["name"] == "rows"]
                    row["view"]["count"] -= 4
                else:
                    broken["steps"][3]["indirect"]["count"] = 12
                path = inputs / (problem + ".ir.json")
                dump(path, broken)
                text = run([admit, "--check", path], True)
                require("Renderer:" in text, "Unexpected rejection", problem, text)
                (inputs / (problem + ".log")).write_text(text, encoding="utf8")
    external = inputs / "SmallExternal.ir.json"
    run(build + ["--renderer", HERE / "SmallExternal.ts", "--shaders", HERE / "shaders.json", "--out", external])
    run(build + ["--renderer", "--verify", external])
    run([admit, "--check", external])
    print("Checked host and GPU counts, reflection limits and four native rejections", flush=True)


def work_digest(inputs):
    return {path.name: digest(path) for path in sorted(inputs.glob("*.ir.json"))}


def check_calls(folder, route, n):
    actual = calls(folder)
    indirect = route == "indirect"
    expected = dict(vkQueueSubmit2=n, vkWaitSemaphores=n, vkCmdDraw=0 if indirect else n,
                    vkCmdDispatch=(4 if indirect else 3) * n, vkCmdBeginRendering=n,
                    vkCmdDrawIndirect=n if indirect else 0, vkCmdDispatchIndirect=n if indirect else 0,
                    vkCmdCopyImageToBuffer=0, vkCmdCopyBuffer=0, vkCmdCopyBufferToImage=0, vkCmdWriteTimestamp2=0,
                    vkCmdUpdateBuffer=0, vkQueueWaitIdle=0)
    require(all(actual[k] == v for k, v in expected.items()), "Driver trace", folder,
            {k: [v, actual[k]] for k, v in expected.items() if actual[k] != v})
    return actual


def metrics(rows, kind):
    fields = FIELDS[kind]
    report = quantiles(rows, fields)
    values = sorted(r[fields[0]] for r in rows)
    report["tail"] = dict(p99=values[math.ceil(.99 * len(values)) - 1], worst=values[-1],
                          overBudget=sum(v > 1000 / 90 for v in values),
                          overReserve=sum(v > 700 / 90 for v in values))
    return report


def launch(exe, inputs, phase, route, kind, folder, warm=6, frames=12):
    args = [exe, inputs, phase, route, kind, folder, str(warm), str(frames)]
    text = execute(args, folder, "verify" if kind == "reinstall" else kind)
    require(text, "Missing device")
    device, = [s.split(" validation=")[0] for s in text.splitlines() if s.startswith("device=")]
    if kind == "reinstall":
        require("reinstall small=67 large=4097 failed=1 retained=2" in text, "Failed capacity change")
        return dict(device=device)
    line, = [s for s in text.splitlines() if s.startswith("flow ")]
    traffic = {k: int(v) for k, v in (s.split("=") for s in line.split()[1:])}
    n = 12 if kind == "verify" else warm + frames
    cap = 67 if phase == "small" else 4097
    active = 65 if phase == "sparse" else cap
    expected = dict(frames=n, capacity=cap, active=active, steps=n * 4 // 3, submits=n, pages=6, draws=n,
                    dispatches=3*n, guards=2*n if route == "indirect" else 0)
    require(all(traffic[k] == v for k, v in expected.items()), "Changed workload", traffic, expected)
    info = dict(device=device, traffic=traffic)
    if kind == "verify":
        require("verified images=12" in text and traffic["reads"] > 0, "Missing CPU check")
        info["pixels"] = digest(folder / "pixels.bin")
    else:
        require(traffic["reads"] == 0, "Unexpected readback")
        if kind == "api":
            info["calls"] = check_calls(folder, route, n)
        else:
            rows = samples(folder, warm, frames)
            require(all((0 < r["gpu_ms"] <= 120000) if kind == "ticks" else r["gpu_ms"] == 0 for r in rows),
                    "Wrong timestamp mode or duration longer than process timeout", folder)
            info["table"] = digest(folder / "samples.csv")
            info["metrics"] = metrics(rows, kind)
    return info


def verify(exe, inputs, out, api):
    doc = dict(binary=digest(exe), plans=work_digest(inputs), verify={}, api={})
    doc["reload"] = launch(exe, inputs, "small", "indirect", "reinstall", out / "reload")
    device = doc["reload"]["device"]
    if "timestamps=0" not in device:
        exercise(exe, inputs, out / "clocks", int(re.search(r"multiview=(\d+)", device).group(1)))
    for kind in (("verify", "api") if api else ("verify",)):
        for name in (("small", "dense") if kind == "verify" else PHASES):
            group = doc[kind][name] = {}
            for route in ROUTES:
                record = launch(exe, inputs, name, route, kind, out / kind / name / route)
                require(record["device"] == doc["reload"]["device"], "Device changed")
                group[route] = record
            a, b = (group[k] for k in ROUTES)
            if kind == "verify":
                require(a["pixels"] == b["pixels"], "Pixel mismatch", name)
            for field in ("rowsBytes", "settingsBytes", "ranges", "comparedBytes", "reads", "descriptors"):
                require(a["traffic"][field] == b["traffic"][field], "Transfer mismatch", name, field)
            print(kind, name, a["traffic"], b["traffic"], flush=True)
    dump(out / "verification.json", doc)


def validate(doc, exe, inputs):
    require(digest(exe) == doc["binary"] and work_digest(inputs) == doc["plans"], "Program changed")
    root = inputs.parent
    for route in ROUTES:
        for name in ("small", "dense"):
            require(digest(root / "verify" / name / route / "pixels.bin") == doc["verify"][name][route]["pixels"]
                    == doc["verify"][name]["direct"]["pixels"], "Pixel evidence changed")
        for name in PHASES:
            require(doc["api"][name][route]["calls"] == check_calls(root / "api" / name / route, route, 18),
                    "API trace changed")


def order(pairs):
    return schedule([(phase + "-" + kind, *ROUTES) for phase in PHASES for kind in FIELDS], pairs)


def summarize(out):
    doc = json.loads((out / "measurements.json").read_text(encoding="utf8"))
    records = {k: [] for k in FIELDS}
    workload = {}
    for expected, entry in zip(order(doc["pairs"]), doc["runs"], strict=True):
        require(expected == (entry["case"], entry["turn"], entry["role"], entry["route"]), "Invalid order")
        phase, kind = entry["case"].split("-")
        folder = out / entry["folder"]
        rows = samples(folder, doc["warmup"], doc["frames"])
        require(digest(folder / "samples.csv") == entry["table"] and metrics(rows, kind) == entry["metrics"],
                "Measured table changed", folder)
        common = {k: v for k, v in entry["traffic"].items() if k not in ("guards", "peakBytes", "barriers")}
        require(workload.setdefault(phase, common) == common, "Workload drift", entry["case"])
        records[kind].append(entry)
    result = {}
    for kind in FIELDS:
        result.update(compare(records[kind], FIELDS[kind]))
    for label, values in result.items():
        tails = [x["metrics"]["tail"] for x in doc["runs"] if x["case"] == label]
        values["allProcesses"] = dict(maxP99=max(x["p99"] for x in tails), worst=max(x["worst"] for x in tails),
                                      overBudget=sum(x["overBudget"] for x in tails),
                                      overReserve=sum(x["overReserve"] for x in tails))
        print(label, values.get("frame_ms_p95", values.get("gpu_ms_p95")), values["allProcesses"])
    dump(out / "summary.json", dict(workload=workload, processes=len(doc["runs"]),
                                    frames=len(doc["runs"]) * doc["frames"], comparisons=result))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ("node", "admit", "exe", "verified", "out"):
        p.add_argument("--" + name, type=Path, required=name == "out")
    mode = p.add_mutually_exclusive_group()
    for name in ("api", "measure", "summarize"):
        mode.add_argument("--" + name, action="store_true")
    p.add_argument("--pairs", type=int, default=6)
    p.add_argument("--warmup", type=int, default=15)
    p.add_argument("--frames", type=int, default=180)
    a = p.parse_args()
    out = a.out.resolve()
    if a.summarize:
        summarize(out)
        return
    exe = a.exe.resolve(strict=True)
    if not a.measure:
        inputs = out / "inputs"
        compile_cases(a.node, a.admit.resolve(strict=True), inputs)
        verify(exe, inputs, out, a.api)
        return
    require(a.pairs > 0 and a.pairs % 6 == 0 and a.warmup >= 3 and a.frames >= 20, "Invalid schedule")
    root = a.verified.resolve(strict=True)
    inputs = root / "inputs"
    doc = json.loads((root / "verification.json").read_text(encoding="utf8"))
    validate(doc, exe, inputs)
    doc.update(source=str(root), frames=a.frames, warmup=a.warmup, pairs=a.pairs, runs=[])
    out.mkdir(parents=True)
    for i, (label, turn, role, route) in enumerate(order(a.pairs)):
        phase, kind = label.split("-")
        folder = out / f"{i:03}-{label}-{turn:02}-{role}"
        entry = launch(exe, inputs, phase, route, kind, folder, a.warmup, a.frames)
        require(doc["reload"]["device"] == entry["device"], "Device changed")
        doc["runs"].append(dict(entry, case=label, turn=turn, role=role, route=route, folder=folder.name))
        if i % 12 == 11:
            print("Measured", i + 1, flush=True)
    validate(doc, exe, inputs)
    dump(out / "measurements.json", doc)
    summarize(out)


if __name__ == "__main__":
    main()
