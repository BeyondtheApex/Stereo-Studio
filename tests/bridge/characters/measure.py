"""Alternate native and ECS tint publications over identical live poses and skin pages."""
from pathlib import Path
import argparse
import hashlib
import json
import math
import os
import statistics
import subprocess

FIELDS = ("submissions", "draws", "dispatches", "pipelines", "allocations", "allocatedBytes", "peakBytes",
          "uploadBytes", "readbackBytes", "palettes", "weights", "uniforms", "nativeBytes", "candidateBytes", "solverCopies")
CLOCKS = ("animation", "publish", "nativeTint", "nativeRecord", "nativeGpu", "nativeComplete",
          "candidateTint", "candidateRecord", "candidateGpu", "candidateComplete",
          "deltaTint", "deltaRecord", "deltaGpu", "deltaComplete")


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def require(test, message):
    if not test:
        raise ValueError(message)


def input_hashes(folder, exe, asset):
    timed = folder / "Timed.ir.json"
    proof = folder / "Mixed.ir.json"
    baseline = json.loads(proof.read_bytes())
    graph = baseline["pipelines"][0]["graph"]
    require(len(graph["steps"]) == 11 and len(graph["outputs"]) == 7, "Invalid timed workload")
    for output in graph["outputs"]:
        require(output["readback"], "No checked readback")
        output["readback"] = False
    require(baseline == json.loads(timed.read_bytes()), "Timed plan changed more than diagnostic readbacks")
    files = [timed, proof, folder / "World.ir.json", asset, exe, *sorted(exe.parent.glob("*.dll"))]
    modules = {arg["module"] for step in graph["steps"] for arg in step.values()
               if isinstance(arg, dict) and "module" in arg}
    for key in sorted(modules):
        module = folder / ".studio" / "renderer" / f"{key}.spv"
        require(digest(module) == key, "Mismatched shader module")
        files.append(module)
    require(len(modules) >= 7, "Missing reference modules")
    return {item.name: digest(item) for item in files}


def stats(data):
    values = sorted(data)
    return dict(median=statistics.median(values), p95=values[math.ceil(.95*len(values))-1],
                p99=values[math.ceil(.99*len(values))-1])


def parse(log, trial, order):
    pairs = []
    budget = None
    device = None
    mode = []
    for line in log.read_text(encoding="utf8").splitlines():
        if line.startswith("device="):
            require("validation=0" in line, "Unexpected validation overhead")
            device = line
        fields = line.split()
        if fields[:1] == ["trial"]:
            mode.append(fields[1:])
        if fields[:1] == ["budget"]:
            require(budget is None, "Duplicate budget row")
            budget = dict(zip(FIELDS, map(int, fields[1:]), strict=True))
        if fields[:1] == ["pair"]:
            values = list(map(float, fields[2:]))
            require(len(values) == 10 and int(fields[1]) == len(pairs) and
                    all(math.isfinite(x) and x >= 0 for x in values), f"Invalid row in {log}")
            for offset in (2, 6):
                tint, record, gpu, complete = values[offset:offset+4]
                require(gpu > 0 and tint+record <= complete+1e-6, "Invalid GPU or CPU interval")
            pairs.append(values + [b-a for a, b in zip(values[2:6], values[6:10], strict=True)])
    require(mode == [[trial, order]], "Mismatched trial or initial order")
    require(device and len(pairs) == 65 and budget and budget["submissions"] == 146 and
            budget["draws"] == 9*146 and budget["dispatches"] == 2*146 and
            budget["solverCopies"] == budget["readbackBytes"] == 0 and
            budget["nativeBytes"] == budget["candidateBytes"] == 1200, "Unmatched workload counters")
    return dict(device=device, budget=budget, log=digest(log), trial=trial, order=order,
                ms={field: stats(values) for field, values in zip(CLOCKS, zip(*pairs), strict=True)})


def schedule(rounds):
    for i in range(rounds):
        for trial in (("AB", "AA") if i % 2 else ("AA", "AB")):
            yield trial, ("reverse" if i % 2 else "first")


def report(out, identity):
    files = sorted(out.glob("trial-*.log"))
    require(len(files) == 2*identity["rounds"], "Missing or extra trial log")
    parsed = []
    for i, (file, mode) in enumerate(zip(files, schedule(identity["rounds"]), strict=True)):
        require(file.name == f"trial-{i:02d}.log", "Invalid trial order")
        parsed.append(parse(file, *mode))
    for item in parsed[1:]:
        require(item["device"] == parsed[0]["device"] and item["budget"] == parsed[0]["budget"],
                "Device or measured budget changed")
    def aggregate(trial):
        return {metric: {k: statistics.median(item["ms"][metric][k] for item in parsed if item["trial"] == trial)
                         for k in ("median", "p95", "p99")} for metric in CLOCKS}
    return dict(**identity, warm=8, pairs=65, trials=parsed, repeatNativeMs=aggregate("AA"),
                medianAcrossTrialsMs=aggregate("AB"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--plans", type=Path)
    parser.add_argument("--exe", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--rounds", type=int, default=6)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    folder = args.out.resolve()
    summary = folder / "report.json"
    if args.check:
        saved = json.loads(summary.read_bytes())
        identity = {k: saved[k] for k in ("rounds", "inputs")}
        require(saved == report(folder, identity), "Timing log or calculated report changed")
        print(f"Verified {saved['rounds']} independent A/A and A/B trials with 65 pairs per process")
        return
    if not args.plans or not args.exe or not 1 <= args.rounds <= 99:
        parser.error("Provide validated --plans, the --exe measurement target and 1 to 99 --rounds")
    plans = args.plans.resolve()
    exe = args.exe.resolve()
    asset = Path(__file__).resolve().parents[3] / "assets/characters/studio.glb"
    identity = dict(rounds=args.rounds, inputs=input_hashes(plans, exe, asset))
    folder.mkdir(parents=True)
    environment = os.environ.copy()
    for key in ("VK_LAYER_VALIDATE_SYNC", "VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC", "VK_INSTANCE_LAYERS"):
        environment.pop(key, None)
    for i, (trial, order) in enumerate(schedule(args.rounds)):
        log = folder / f"trial-{i:02d}.log"
        command = [exe, plans, asset, trial, order]
        with log.open("xb") as stream:
            subprocess.run(command, env=environment, stdout=stream, stderr=subprocess.STDOUT,
                           cwd=plans, check=True, timeout=90)
        parse(log, trial, order)
    require(identity["inputs"] == input_hashes(plans, exe, asset), "Workload changed during measurement")
    result = report(folder, identity)
    summary.write_text(json.dumps(result, indent=2)+"\n", encoding="utf8")
    print(json.dumps(result["medianAcrossTrialsMs"], indent=2))


if __name__ == "__main__":
    main()
