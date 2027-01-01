"""Replay all three native shutter strategies across two installed binaries.

Reuse the original workload, frame checks and HDR payloads. Each strategy
is compared to the same strategy under two baseline controls. Timing and
counter scopes are independent of the long-running application ledger.
"""
import argparse
import csv
import json
import math
from pathlib import Path
import statistics as st
import sys

import compare_frozen as camera
from compare_frozen import check, digest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/performance"))
import trends
from measure import machine, run_process


def save(path, value):
    with path.open("x", encoding="utf8") as f:
        json.dump(value, f, ensure_ascii=False, indent=2, allow_nan=False)
        f.write("\n")


def inputs(native, cases):
    check(native.is_file() and native.name == "studio_frozen_camera.exe", "Expected a native camera installation")
    for folder in ("spv", "assets"):
        check(any(p.is_file() for p in (native.parent / folder).rglob("*")), "Missing " + folder)
    return camera.fixed_inputs(native, cases / "camera-only.ir.json")


def pinned(paths, cases):
    check(set(paths) == {"A", "C"}, "Supply both installations")
    locations = list(paths.values())
    check(len(set(locations)) == 2, "Identical installation")
    source = json.loads((cases / "camera-only.ir.json").read_bytes())
    # This experiment fixes the original independent mono plan. A different
    # draw workload needs its own timing comparison.
    output = source["outputs"]
    check("compute" not in source and len(output["pipelines"]) == 2 and
          len(output["pipelines"][0]["views"]) == 2 and
          [t["layers"] for t in output["targets"] if t["name"] == "pair"] == [2] and
          len(output["pipelines"][1]["views"]) == 1 and output["pipelines"][1].get("samples", 1) == 1 and
          [t["layers"] for t in output["targets"] if t["name"] == "record"] == [1], "Changed camera plan")
    entries = {k: inputs(Path(p), cases) for k, p in paths.items()}
    a, c = [entries[k]["runtime"] for k in ("A", "C")]
    trends.players.check_components(dict(A=a, B=a, C=c), None)
    return entries


def schedule(manifest, root):
    check(manifest["protocol"] == 1 and manifest["output"] == str(root), "Incorrect benchmark directory")
    check(manifest["machine"]["model"].startswith(manifest["cpu"]) and manifest["cpu"].strip(),
          "Changed CPU identity")
    check(type(manifest["reverse"]) is bool, "Unknown schedule")
    warm = [(case, tag, -1) for case in camera.CASES for tag in "AC"]
    timed = trends.schedule(list(camera.CASES), manifest["rounds"], reverse=manifest["reverse"])
    for case, tag, block in [*warm, *timed]:
        key = "C" if tag == "C" else "A"
        exe = Path(manifest["paths"][key])
        folder = root / f"{case}-{tag}-{block:02d}"
        yield case, tag, block, folder, [str(exe), str(exe.parent), manifest["cases"],
                                       str(folder), camera.CASES[case], "--hd"]


def capture(args, root):
    paths = {"A": str(args.reference.resolve()), "C": str(args.candidate.resolve())}
    cases = args.cases.resolve()
    manifest = dict(protocol=1, output=str(root), paths=paths, cases=str(cases), cpu=args.cpu,
                    machine=machine(args.cpu), rounds=args.rounds, reverse=args.reverse,
                    packages=pinned(paths, cases))
    jobs = list(schedule(manifest, root))
    root.mkdir(parents=True, exist_ok=False)
    save(root / "manifest.json", manifest)
    for case, tag, _, folder, argv in jobs:
        folder.mkdir()
        rc, host, time = run_process(argv, root, folder / "stdout.log", 120)
        check(rc == 0, "Native failure in " + str(folder))
        save(folder / "run.json", dict(argv=argv, host=host, elapsed_ms=time * 1000))
        print(folder.name, round(time * 1000), "ms", flush=True)


def sample(folder, stats):
    current = trends.loads.read(folder / "run.json")
    check(current["host"] is not None and math.isfinite(current["elapsed_ms"]) and
          current["elapsed_ms"] > 0, "Incomplete process record")
    with (folder / "metrics.csv").open(encoding="utf8", newline="") as stream:
        frames = list(csv.DictReader(stream))
    measured = frames[camera.WARMUP:]
    intervals = [float(row["interval"]) for row in measured]
    data = dict(frame_p50=st.median(intervals), frame_p95=stats["interval_p95"],
                frame_p99=trends.percentile(intervals, .99), frame_worst=max(intervals),
                miss=100 * stats["over"] / len(intervals),
                gpu99=trends.percentile([float(row["gpu"]) for row in measured], .99))
    data["busy"] = trends.percentile([max(0., float(row["interval"]) - float(row["wait"])) for row in measured])
    for key in ("wait", "physics", "animation", "prepare", "submit", "gpu", "skin", "shadow"):
        data[key] = stats[key + "_p95"]
    for key, count in (("upload", "upload_bytes"), ("readback", "read_bytes"), ("copy", "copy_bytes")):
        data[key] = stats[count] / (1024 * len(measured))
    data.update(trends.process_metrics(current["host"], camera.TOTAL))
    # Keep physical work independent of wall times, queue lag and allocations.
    keys = "frame tick version lower upper copy_bytes upload_bytes read_bytes draws views".split()
    work = trends.signature([[int(row[k]) for k in keys] for row in frames])
    return data, work


def comparison(samples, packages):
    controls = [samples[k] for k in "ABC"]
    base, repeat, new = controls
    first = trends.aggregate(base, repeat, base)
    last = trends.aggregate(*controls)
    points = [dict(binary=trends.players.executable(packages[key]["runtime"]), values=values)
              for key, values in (("A", first), ("C", last))]
    changes = {k: trends.changes(points, k) for k in first}
    return dict(baseline=first, candidate=last, changes=changes,
                alarms=[k for k, v in changes.items() if v["flag"] in ("drift", "regression")],
                meetsReserve=last["frame_p95"]["value"] <= 700/90)


def replay(root):
    manifest = trends.loads.read(root / "manifest.json")
    packages = pinned(manifest["paths"], Path(manifest["cases"]))
    check(packages == manifest["packages"], "Programs, libraries, shaders or inputs changed")
    identity = None
    proof = {"manifest.json": digest(root / "manifest.json")}
    modes = {k: {tag: [] for tag in "ABC"} for k in camera.CASES}
    workload = {}
    records = []
    jobs = list(schedule(manifest, root))
    check({p for p in root.iterdir() if p.is_dir()} == {row[3] for row in jobs}, "Different set of processes")
    for case, tag, block, folder, argv in jobs:
        state, stats = camera.summarize(folder, case, argv, 0)
        check("validation=0" in state["device"], "Profiling under validation")
        if identity is None:
            identity = state
        check(state == identity, "Changed device, world, eyes or camera pixels in " + folder.name)
        data, work = sample(folder, stats)
        check(work == workload.setdefault(case, work), "Physical workload changed in " + folder.name)
        for name in ("stdout.log", "metrics.csv", "run.json"):
            proof[folder.name + "/" + name] = digest(folder / name)
        if block < 0:
            continue
        samples = modes[case][tag]
        check(block == len(samples), "Changed timing order")
        samples.append(data)
        records.append(dict(case=case, tag=tag, block=block, **stats))
    results = {camera.CASES[k]: comparison(values, packages) for k, values in modes.items()}
    for label, stats in results.items():
        selected = [row for row in records if camera.CASES[row["case"]] == label]
        stats["misses"] = {tag: sum(row["over"] for row in selected if row["tag"] == tag)
                           for tag in "ABC"}
        stats["reserved"] = {tag: max(row["peak"] for row in selected if row["tag"] == tag)
                             for tag in "ABC"}
    summary = dict(results=results, workload=workload, processes=len(records), prime=len(jobs)-len(records),
                   frames=len(records) * (camera.TOTAL-camera.WARMUP), identity=identity,
                   samples=records, proof=proof)
    # JSON object keys (including frame numbers) must replay identically.
    return json.loads(json.dumps(summary, allow_nan=False))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path)
    parser.add_argument("--candidate", type=Path)
    parser.add_argument("--cases", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--rounds", type=int, default=4)
    parser.add_argument("--cpu")
    parser.add_argument("--reverse", action="store_true")
    parser.add_argument("--verify", action="store_true")
    args = parser.parse_args()
    root = args.output.resolve()
    if not args.verify:
        if not all((args.reference, args.candidate, args.cases, args.cpu)):
            parser.error("Supply reference, candidate, cases and cpu")
        capture(args, root)
    result = replay(root)
    if args.verify:
        check(result == trends.loads.read(root / "verified.json"), "Measurement evidence changed")
    else:
        save(root / "verified.json", result)
    print(result["processes"], "processes", result["frames"], "measured frames")
    for label, row in result["results"].items():
        frame = row["candidate"]["frame_p95"]
        print(label, "P95", frame["value"], "paired", frame["paired"], frame["twin"],
              "noise", frame["noise"], "misses", row["misses"], "alarms", row["alarms"])


if __name__ == "__main__":
    main()
