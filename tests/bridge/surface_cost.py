"""Measure identical solver, pose and graph work while replacing recorded host data."""
import argparse
import copy
import csv
import json
import math
from pathlib import Path
import statistics
import struct

from surface_player import ENGINE, HERE, build, check, raw, run, save
from bundle import sha
from bench import check_gpu_interval

WARM, FRAMES, HZ = 16, 144, 240
TICKS = FRAMES//2
PAD, FLUID = 143*16, 414*16
ROW = PAD+FLUID+64
# A replays the loads with direct surfaces, B replays all three channels,
# C supplies all three live. The second A in each row measures A/A noise.
ORDERS = ("AABC", "CBAA", "BAAC", "CAAB")
BASE = (0, 3, 1, 2)


def load(path):
    return json.loads(path.read_bytes())


def capture_spec(spec):
    cfg = copy.deepcopy(spec)
    p = cfg["physics"]
    for port in [p, p.get("feedback"), p.get("deformable"), p.get("fluid"), *cfg.get("tables", [])]:
        if port:
            port["unit"] = "capture"
    return cfg


def capture(args, name, spec):
    folder = args.out
    path = save(folder/(name+".bindings.json"), capture_spec(spec))
    log = run(args.player, "--program", folder/"SurfaceCapture.ir.json", "--bindings", path,
              "--headless", "--profile", "--validate", "--fps", str(HZ), "--frames", str(FRAMES),
              "--readback", name, cwd=folder)
    (folder/(name+".log")).write_text(log, encoding="utf8")
    check("Vulkan errors=0 warnings=0" in log and f"renderer frames={FRAMES} programs=1 submissions={FRAMES}" in log,
          "Invalid history capture")
    data = (folder/name/"history.bin").read_bytes()
    check(len(data) == TICKS*ROW, "Missing history records")
    for tick in range(TICKS):
        start = tick*ROW
        generation, sample = struct.unpack_from("<QQ", data, start+48)
        check(generation != 0 and sample == tick, "Missing or unordered history")
        if tick:
            check(data[start+64:start+ROW] != data[start+64-ROW:start], "No publication change")
    return data


def variants(spec, data):
    def recording(unit, port, stride, offset, size):
        samples = []
        for i in range(TICKS):
            start = i*ROW+offset
            # Each step is visible at two display boundaries. Publish
            # between the last old display and the first new display.
            t = (2*i-.5)/HZ if i else 0
            words = raw(data[start:start+size])
            if port == "loads":
                words += [0]*24
            samples.append(dict(t=t, words=words))
        return dict(unit=unit, port=port, stride=stride, samples=samples)
    direct = copy.deepcopy(spec)
    direct.pop("runtime")
    direct["physics"].pop("feedback")
    direct["tables"] = [recording("impact", "loads", 32, 32, 32)]
    offline = copy.deepcopy(direct)
    offline["physics"].pop("deformable")
    offline["physics"].pop("fluid")
    offline["tables"] += [recording("impact", "deformable", 16, 64, PAD),
                          recording("spill", "fluid", 16, 64+PAD, FLUID)]
    return dict(A=direct, B=offline, C=spec)


def identity(args):
    folder = args.out
    files = [args.player, Path(__file__), HERE/'surface_player.py', *args.player.parent.glob("*.dll"), *folder.glob("*.ir.json"),
             *folder.glob("*.bindings.json"), *(folder/".studio/renderer").glob("*.spv")]
    hashes = {path.name: sha(path) for path in files}
    for path in files:
        if path.suffix == ".spv":
            check(hashes[path.name] == path.stem, "Shader digest changed")
    history = folder/"proofC/history.bin"
    for label in "ABC":
        name = "proof"+label
        path = folder/name/"history.bin"
        hashes[name+".log"] = sha(folder/(name+".log"))
        check(sha(path) == sha(history), "Solver history differs "+label)
    spec = load(folder/"dynamics.bindings.json")
    for label, expected in variants(spec, history.read_bytes()).items():
        check(load(folder/(label+".bindings.json")) == expected, "Stimulus changed "+label)
        check(load(folder/("proof"+label+".bindings.json")) == capture_spec(expected),
              "Validation source differs from timing "+label)
    return dict(hashes=hashes, history=sha(history), warmup=WARM, frames=FRAMES, fps=HZ,
                order=list(ORDERS), base=list(BASE))


def stats(values):
    values = sorted(values)
    return dict(median=statistics.median(values), p95=values[math.ceil(.95*len(values))-1],
                p99=values[math.ceil(.99*len(values))-1])


def read(folder, name, variant):
    log, metrics = folder/(name+".log"), folder/(name+".csv")
    trace = log.read_text(encoding="utf8")
    device, = [s for s in trace.splitlines() if s.startswith("device=")]
    line, = [s for s in trace.splitlines() if s.startswith("renderer_inputs ")]
    check("validation=0" in device and f"renderer frames={FRAMES} programs=2 submissions={2*FRAMES} " in trace
          and " exports=0 " in trace and "Vulkan errors=0 warnings=0" in trace, "Invalid timed launch")
    fields = dict(f.split("=", 1) for f in line.split()[1:])
    sampled = float(fields.pop("sample_ms"))
    cost = {k: int(v) for k, v in fields.items()}
    active, live = variant == "C", variant != "B"
    tables = dict(A=1, B=3, C=0)[variant]
    expect = dict(samples=FRAMES, pose_bindings=FRAMES, pose_bytes=112*FRAMES,
                  solver_ticks=TICKS-1, solver_leases=TICKS, runtime_ticks=TICKS-1 if active else 0,
                  feedback_hits=TICKS if active else 0, feedback_pages=3 if active else 0,
                  feedback_compared=(TICKS-3)*32 if active else 0, feedback_ranges=TICKS if active else 0,
                  surface_bindings=2*FRAMES if live else 0, surface_bytes=(PAD+FLUID)*FRAMES if live else 0,
                  feedback_batches=TICKS-1 if active else 0, feedback_rows=TICKS if active else 0,
                  solver_bridge_upload=3*128+(TICKS-3)*32 if active else 0,
                  recording_publications=tables*TICKS, recording_hits=tables*TICKS)
    check(all(cost[key] == value for key, value in expect.items()), f"Changed sources {expect} vs {cost}")
    check(math.isfinite(sampled) and sampled > 0, "Missing source timing")
    rows = list(csv.DictReader(metrics.read_text(encoding="utf8").splitlines()))
    check([int(m["frame"]) for m in rows] == list(range(WARM, FRAMES)), "Missing timed frames")
    times = {k: [] for k in ("record_submit_ms", "wait_ms", "gpu_ms", "cycle_ms")}
    fixed = None
    for row in rows:
        check_gpu_interval(row['frame'], row)
        record, wait, gpu = (float(row[k]) for k in ("record_submit_ms", "wait_ms", "gpu_ms"))
        for key, value in zip(times, (record, wait, gpu, record+wait), strict=True):
            check(math.isfinite(value) and value >= 0, "Invalid clock")
            times[key].append(value)
        work = {k: int(v) for k, v in row.items() if k not in times and k != "frame"}
        check(record > 0 and gpu > 0 and work["submissions"] == work["dispatches"] == 2 and
              work["barriers"] > 0 and work["allocated_bytes"] > 0 and
              not any(work[k] for k in ("allocations", "traces", "pipeline_builds", "pipeline_hits",
                                        "draws", "upload_bytes", "readback_bytes", "copy_bytes")),
              f"Extra timed work {work}")
        fixed = fixed or work
        check(fixed == work, "Changed GPU work")
    # Even frames advance the solver. Odd frames sample the same publication.
    # Separate them so the aggregate median never hides either distribution.
    clock = {key: stats(data) for key, data in times.items()}
    for phase, parity in (("advance", 0), ("reuse", 1)):
        for key in ("cycle_ms", "record_submit_ms"):
            clock[phase+"_"+key] = stats(times[key][parity::2])
    return dict(variant=variant, device=device, work=fixed, inputs=cost, mean_sample_us=sampled*1000/FRAMES,
                ms=clock, log=sha(log), csv=sha(metrics))


def trial(args, name, variant):
    folder = args.out
    log = run(args.player, "--program", "Timed.ir.json", "--bindings", variant+".bindings.json",
              "--headless", "--profile", "--fps", str(HZ), "--frames", str(FRAMES), "--warmup", str(WARM),
              "--metrics", name+".csv", cwd=folder)
    (folder/(name+".log")).write_text(log, encoding="utf8")
    return read(folder, name, variant)


def prepare(args):
    folder = args.out
    folder.mkdir(parents=True)
    spec = build(args, folder)
    run(args.node, ENGINE/"authoring/build.mjs", "--renderer", HERE/"SurfaceCapture.ts",
        "--shaders", HERE/"surface-capture.json", "--out", folder/"SurfaceCapture.ir.json", cwd=folder)
    timed = load(folder/"SurfacePlayer.ir.json")
    for pipeline in timed["pipelines"]:
        for output in pipeline["graph"]["outputs"]:
            output["readback"] = False
    save(folder/"Timed.ir.json", timed)
    history = capture(args, "proofC", spec)
    sources = variants(spec, history)
    for label, source in sources.items():
        save(folder/(label+".bindings.json"), source)
        if label != "C":
            check(capture(args, "proof"+label, source) == history, "History mismatch "+label)
    inputs = identity(args)
    pilots = [trial(args, "pilot"+v, v) for v in "ABC"]
    for item in pilots:
        check(item["device"] == pilots[0]["device"] and item["work"] == pilots[0]["work"], "Pilot mismatch")
    check(identity(args) == inputs, "Inputs changed during preparation")
    traffic = {p["variant"]: p["inputs"] for p in pilots}
    check(traffic["A"]["recording_bytes"] == traffic["C"]["solver_bridge_upload"] > 0 and
          traffic["B"]["recording_bytes"] > traffic["A"]["recording_bytes"] and
          traffic["C"]["recording_bytes"] == 0, "Changed control traffic")
    save(folder/"frozen.json", dict(inputs=inputs, device=pilots[0]["device"], work=pilots[0]["work"],
                                    traffic=traffic))
    print("Identical 72-tick pose, joint, deformable and fluid records. Timed graphs match.")


def compare(args, execute):
    folder = args.out
    frozen = load(folder/"frozen.json")
    check(identity(args) == frozen["inputs"], "Changed frozen inputs")
    trials, sets = [], []
    for i, labels in enumerate(ORDERS):
        runs = []
        for j, v in enumerate(labels):
            name = f"{i}-{j}-{v}"
            item = trial(args, name, v) if execute else read(folder, name, v)
            check(item["device"] == frozen["device"] and item["work"] == frozen["work"], "Changed workload")
            check(item["inputs"] == frozen["traffic"][v], "Changed source or transfer budget "+v)
            runs.append(item)
        trials.extend(runs)
        a = runs[BASE[i]]
        repeat, = [v for v in runs if v["variant"] == "A" and v is not a]
        sets.append([a, repeat, runs[labels.index("B")], runs[labels.index("C")]])

    def summary(get):
        base, *arms = [list(col) for col in zip(*[[get(x) for x in row] for row in sets], strict=True)]
        result = dict(medians=[statistics.median(values) for values in (base, *arms)])
        for key, series in zip(("repeat", "replay", "live"), arms, strict=True):
            changes = [(b-a)*100/a for a, b in zip(base, series, strict=True)]
            result[key] = dict(deltas=changes, median=statistics.median(changes))
        return result

    values = {"sample_us": summary(lambda x: x["mean_sample_us"])}
    for key in trials[0]["ms"]:
        for stat in ("median", "p95", "p99"):
            values[key+"_"+stat] = summary(lambda x: x["ms"][key][stat])
    check(identity(args) == frozen["inputs"], "Inputs changed during timing")
    return dict(frozen=frozen, trials=trials, summary=values)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["prepare", "run", "verify"])
    parser.add_argument("--player", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--node", default="node")
    args = parser.parse_args()
    args.out = args.out.resolve()
    args.player = args.player.resolve(strict=True)
    if args.action == "prepare":
        prepare(args)
    else:
        report = args.out/"report.json"
        if args.action == "run":
            check(not report.exists(), "A timing report already exists")
            save(report, compare(args, True))
        actual = compare(args, False)
        check(load(report) == actual, "Invalid timing evidence")
        print(json.dumps(actual["summary"], indent=2))
