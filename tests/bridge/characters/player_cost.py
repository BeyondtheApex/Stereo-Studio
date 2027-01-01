"""Pin one shipping player and compare two equivalent host publishers in interleaved triplets."""
import argparse
import csv
import json
import math
from pathlib import Path
import statistics
import subprocess

from measure import digest, input_hashes, require, stats
from player import build, checked, save, snapshot, words

WARM, STEADY, HZ, START = 16, 256, 120, .125
FRAMES = WARM+STEADY
ORDER = ("AAB", "BAA", "ABA", "ABA")
# In the two ABA triplets the repeated A is last, then first. Each A/B and
# each A/A comparison has two forward and two reverse trials.
BASE = (0, 2, 0, 2)


def variants(spec):
    recorded = {k: v for k, v in spec.items() if k not in ("runtime", "physics")}
    pose = dict(unit="actors", port="poses", stride=4,
                samples=[dict(t=0, words=words(0, 0, 0, 1, -.4, 1.18, .23)+[0]*21)])
    table = dict(unit="actors", port="tint", stride=16, samples=[])
    runtime = spec["runtime"]
    runtime["edits"] = runtime["edits"][:3]
    for i in range(FRAMES):
        right = words(.25+i/1024, .125, .9, 1)
        table["samples"].append(dict(t=START+i/HZ if i else 0, words=words(*([1]*8))+right))
        runtime["edits"].append(dict(tick=int(START*HZ)+i, column="tint", space="cast", owner="right", words=right))
    return {"A": dict(recorded, tables=[pose, table]), "B": dict(recorded, tables=[pose], runtime=runtime)}


def identity(args):
    folder = args.out
    hashes = input_hashes(folder, args.player, folder/"studio.glb")
    for name in ("studio.face.json", "host.bindings.json", "A.bindings.json", "B.bindings.json"):
        hashes[name] = digest(folder/name)
    for variant, expected in variants(json.loads((folder/"host.bindings.json").read_bytes())).items():
        actual = json.loads((folder/f"{variant}.bindings.json").read_bytes())
        require(actual == expected, "Incompatible publisher stimulus")
    return dict(hashes=hashes, frames=FRAMES, warmup=WARM, fps=HZ, seek=START, order=ORDER, baseline=BASE)


def run(args, name, variant, proof=False):
    folder = args.out
    options = ["--validate", "--readback", folder/name] if proof else ["--warmup", str(WARM)]
    plan = "Mixed.ir.json" if proof else "Timed.ir.json"
    result = subprocess.run([args.player, "--program", folder/plan, "--bindings", folder/(variant+".bindings.json"),
                             "--headless", "--profile", "--frames", str(6 if proof else FRAMES),
                             "--time", str(START), "--fps", str(HZ), "--metrics", folder/(name+".csv"), *options],
                            cwd=folder, timeout=70, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, errors="replace")
    (folder/(name+".log")).write_text(result.stdout, encoding="utf8")
    require(not result.returncode, result.stdout)
    if proof:
        checked(result.stdout, folder/(name+".csv"), 6, 1, 9, 32071552)
        return snapshot(folder/name)
    return read(folder, name, variant)


def read(folder, name, variant):
    log, csvfile = folder/(name+".log"), folder/(name+".csv")
    lines = log.read_text(encoding="utf8").splitlines()
    device, = [s for s in lines if s.startswith("device=")]
    summary, = [s for s in lines if s.startswith("renderer frames=")]
    publisher, = [s for s in lines if s.startswith("renderer_inputs ")]
    require("validation=0" in device and f"renderer frames={FRAMES} programs=1 submissions={FRAMES} " in summary and
            " exports=0 " in summary and any("Vulkan errors=0 warnings=0" in s for s in lines), "Player execution")
    data = dict(field.split("=", 1) for field in publisher.split()[1:])
    sampled = float(data.pop("sample_ms"))
    cost = {k: int(v) for k, v in data.items()}
    ecs = variant == "B"
    require(cost["samples"] == cost["actor_samples"] == FRAMES and cost["geometry_bytes"] > 0 and
            cost["map_bytes"] == 3*2048*2048*4 and cost["palette_bytes"] > 0 and
            not cost["solver_ticks"] and not cost["solver_bridge_upload"] and
            cost["runtime_ticks"] == (int(START*HZ)+FRAMES-1 if ecs else 0) and
            cost["recording_publications"] == (1 if ecs else FRAMES+1) and
            cost["recording_hits"] == FRAMES-1 and cost["column_publications"] == (FRAMES if ecs else 0)
            and not cost["column_hits"] and math.isfinite(sampled) and sampled > 0, ("Source traffic", cost))
    # One immutable pose and three rotating tint pages. Only the final
    # 16-byte row changes after each page has its initial 48-byte copy.
    for key, expected in (("bytes", 112+3*48+(FRAMES-3)*16), ("compared", (FRAMES-3)*48),
                          ("pages", 4), ("ranges", FRAMES+1)):
        require(cost["recording_"+key]+cost["column_"+key] == expected, ("Source budget", key))
    rows = list(csv.DictReader(csvfile.read_text(encoding="utf8").splitlines()))
    require([int(row["frame"]) for row in rows] == list(range(WARM, FRAMES)), "Frame sequence")
    times = {key: [] for key in ("record_submit_ms", "wait_ms", "gpu_ms", "cycle_ms")}
    workload = None
    for row in rows:
        record, wait, gpu = (float(row[k]) for k in ("record_submit_ms", "wait_ms", "gpu_ms"))
        for key, value in zip(times, (record, wait, gpu, record+wait), strict=True):
            require(math.isfinite(value) and value >= 0, "Non-finite time")
            times[key].append(value)
        counters = {k: int(v) for k, v in row.items() if k not in times and k != "frame"}
        require(gpu > 0 and record > 0 and counters["draws"] == 9 and counters["dispatches"] == 2 and
                counters["submissions"] == 1 and counters["barriers"] > 0 and counters["allocated_bytes"] > 0
                and not any(counters[k] for k in ("allocations", "traces", "pipeline_builds", "pipeline_hits",
                                                  "upload_bytes", "readback_bytes", "copy_bytes")), counters)
        workload = workload or counters
        require(workload == counters, "Changed steady-state GPU work")
    return dict(variant=variant, device=device, work=workload, inputs=cost, sample_us=sampled*1000/FRAMES,
                ms={k: stats(v) for k, v in times.items()}, log=digest(log), csv=digest(csvfile))


def normalized(v):
    return json.loads(json.dumps(v, allow_nan=False))


def compare(args):
    folder = args.out
    frozen = json.loads((folder/"frozen.json").read_bytes())
    require(frozen["inputs"] == normalized(identity(args)), "Changed player inputs")
    for arm in "AB":
        require(snapshot(folder/("proof"+arm)) == frozen["proof"], "Output proof mismatch")
    rows = []
    units = []
    for i, order in enumerate(ORDER):
        checks = [read(folder, f"{i}-{j}-{v}", v) for j, v in enumerate(order)]
        a = checks[BASE[i]]
        b, = [item for item in checks if item["variant"] == "B"]
        repeat, = [item for item in checks if item["variant"] == "A" and item is not a]
        rows.append([a, repeat, b])
        units.extend(checks)
    for row in units:
        require(row["device"] == frozen["device"] and row["work"] == frozen["work"], "Device or work changed")
        for field in ("geometry_bytes", "map_bytes", "palette_bytes", "morph_bytes", "uniform_bytes"):
            require(row["inputs"][field] == units[0]["inputs"][field], "Mismatched "+field)
    return dict(frozen=frozen, runs=units, summary=summarize(rows))


def summarize(rows):
    def measure(get):
        base, repeated, candidate = map(list, zip(*[[get(item) for item in row] for row in rows], strict=True))
        def differences(other):
            return [(b-a)*100/a for a, b in zip(base, other, strict=True)]
        aa, ab = differences(repeated), differences(candidate)
        return dict(values=[base, repeated, candidate], median=list(map(statistics.median, (base, repeated, candidate))),
                    aa_percent=aa, ab_percent=ab, paired_median=[statistics.median(aa), statistics.median(ab)])
    summary = {key: measure(lambda r: r["ms"][key]["p95"]) for key in ("record_submit_ms", "gpu_ms", "cycle_ms")}
    summary["input_mean_us"] = measure(lambda r: r["sample_us"])
    return summary


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("action", choices=("prepare", "run", "verify"))
    p.add_argument("--node", default="node")
    p.add_argument("--player", type=Path, required=True)
    p.add_argument("--out", type=Path, required=True)
    args = p.parse_args()
    folder = args.out = args.out.resolve()
    args.player = args.player.resolve()
    if args.action == "prepare":
        folder.mkdir(parents=True)
        spec = build(args, folder)
        timed = json.loads((folder/"Mixed.ir.json").read_bytes())
        for entry in timed["pipelines"][0]["graph"]["outputs"]:
            entry["readback"] = False
        save(folder/"Timed.ir.json", timed)
        for tag, config in variants(spec).items():
            save(folder/f"{tag}.bindings.json", config)
        hashes = identity(args)
        a, b = (run(args, "proof"+v, v, True) for v in "AB")
        require(a == b and len(a) == 7, "Different diagnostic images or animation")
        pilot = [run(args, "pilot"+v, v) for v in "AB"]
        require(pilot[0]["work"] == pilot[1]["work"] and pilot[0]["device"] == pilot[1]["device"] and
                identity(args) == hashes, "Pilot input mismatch")
        save(folder/"frozen.json", dict(inputs=hashes, proof=a, device=pilot[0]["device"], work=pilot[0]["work"]))
        print("Identical animation, material outputs, player, modules and GPU work")
        return
    if args.action == "run":
        frozen = json.loads((folder/"frozen.json").read_bytes())
        require(frozen["inputs"] == normalized(identity(args)) and not (folder/"report.json").exists(), "Frozen inputs")
        for i, order in enumerate(ORDER):
            for j, variant in enumerate(order):
                result = run(args, f"{i}-{j}-{variant}", variant)
                require(result["device"] == frozen["device"] and result["work"] == frozen["work"], "Pilot mismatch")
        result = compare(args)
        save(folder/"report.json", result)
        print(json.dumps(result["summary"]))
    require(json.loads((folder/"report.json").read_bytes()) == normalized(compare(args)), "Invalid report")
    print("Verified 4 interleaved triplets and 3072 steady frames")


if __name__ == "__main__":
    main()
