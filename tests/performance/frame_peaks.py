"""Keep process peaks and every missed display interval, with optional isolated queue diagnostics."""
import argparse
import csv
import json
import math
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT/"tools"))
from performance import players, trends
from workloads import read, require, sha
# The GPU study also has a paired.py. Keep the local performance
# controls first when this diagnostic runs under unittest discovery.
sys.path.append(str(ROOT/"tests/gpu"))
from check_timeline import host_rows


# These durations overlap. They describe where to look, not an additive breakdown.
DURATIONS = ("frame_ms", "wait_ms", "physics_ms", "animation_ms", "pose_stage_ms",
             "prepare_ms", "submit_ms", "gpu_ms", "surface_ms")
COUNTS = ("frame", "version", "tick", "sim_steps", "render_upload_bytes", "render_readback_bytes", "draws")


def submissions(log, rows):
    """Only for indexed offscreen display runs, one render submission per version."""
    gpu = [item for _, item in host_rows(log, "gpu_submit") if item["source"] == "render"]
    require(len(rows) == len(gpu) > 0, "Missing or extra render submission")
    points = {}
    for row, submit in zip(rows, gpu, strict=True):
        require(int(submit["version"]) == row["version"] and submit["result"] == "0",
                "Invalid render handoff")
        point = int(submit["point"])
        require(point > points.get(submit["queue"], 0), "Non-increasing queue point")
        points[submit["queue"]] = point
        start, before, locked, end = (int(submit[key]) for key in
                                      ("record_ns", "submit_ns", "locked_ns", "return_ns"))
        # frame_ms and submit_ms use four decimal places in the CSV.
        first = row["frame_start_ns"]
        require(first <= start <= before <= locked <= end <= first+row["frame_ms"]*1e6+100,
                "Render handoff falls outside its application frame")
        phases = dict(record_ms=(before-start)*1e-6, lock_ms=(locked-before)*1e-6,
                      dispatch_ms=(end-locked)*1e-6, outside_ms=row["submit_ms"]-(end-start)*1e-6)
        require(phases["outside_ms"] >= -.0001, "Recording outside measured submit interval")
        row.update(point=point, **{k: round(max(0, v), 7) for k, v in phases.items()})


SOLVER_COUNTS = ("px_solves", "px_submits", "px_solve_submits", "px_publish_submits",
                 "px_sdk_timed", "px_sdk_waits", "px_host_waits")
SOLVER_TIMES = ("px_lock_ms", "px_submit_ms", "px_simulate_ms", "px_fetch_ms", "px_particle_fetch_ms",
                "px_wait_ms", "px_sdk_gpu_ms", "px_sdk_wait_ms", "px_summary_gpu_ms", "px_snapshot_gpu_ms")


def solver_fields(row):
    counts = {key: int(row[key]) for key in SOLVER_COUNTS}
    times = {key: float(row[key]) for key in SOLVER_TIMES}
    require(all(n >= 0 for n in counts.values()) and counts["px_solves"] == int(row["sim_steps"]) and
            counts["px_solve_submits"] + counts["px_publish_submits"] == counts["px_submits"] and
            counts["px_sdk_timed"] == counts["px_solve_submits"], "Incomplete physics submission profile")
    require(all(math.isfinite(v) and v >= 0 for v in times.values()), "Invalid solver duration")
    return {**counts, **times}


def step_summary(rows, budget, solver):
    # Nested waits and GPU intervals overlap. Keep a complete slow row beside
    # the individual quantiles so unrelated P95 values cannot be added up.
    fields = DURATIONS + (SOLVER_TIMES + SOLVER_COUNTS if solver else ())
    return dict(frames=len(rows), missed=sum(r["frame_ms"] > budget for r in rows),
                over70pct=sum(r["frame_ms"] > .7 * budget for r in rows),
                peak=max(rows, key=lambda r: r["frame_ms"]),
                p95={k: trends.percentile([r[k] for r in rows]) for k in fields})


def inspect(path, settings, trace=None, *, solver=False):
    warm = settings["warmup"]
    with path.open(encoding="utf-8-sig", newline="") as f:
        rows = [{**{k: int(r[k]) for k in (*COUNTS, "frame_start_ns")},
                 **{k: float(r[k]) for k in DURATIONS},
                 **(solver_fields(r) if solver else {})} for r in csv.DictReader(f)]
    require(0 <= warm < len(rows) and all(r["frame"] == i for i, r in enumerate(rows)),
            "Incomplete frame sequence")
    require(all(math.isfinite(r[k]) and r[k] >= 0 for r in rows for k in DURATIONS),
            "Invalid stage measurement")
    if trace is not None:
        submissions(trace, rows)
    steady = rows[warm:]
    def maximum(field):
        return max(steady, key=lambda r: r[field])

    missed = [r for r in steady if r["frame_ms"] > settings["budgetMs"]]
    targets = {maximum("frame_ms")["frame"], maximum("submit_ms")["frame"], 50}
    targets.update(r["frame"] for r in missed)
    data = dict(frames=len(steady), missed=len(missed), csv=sha(path),
                peak=maximum("frame_ms"), submit=maximum("submit_ms"),
                samples=[r for r in rows if any(r["frame"]+d in targets for d in (-1, 0, 1))])
    data["bySteps"] = {str(n): step_summary([r for r in steady if r["sim_steps"] == n],
                                            settings["budgetMs"], solver)
                       for n in sorted({r["sim_steps"] for r in steady})}
    if trace is not None:
        data["phases"] = {key: maximum(key) for key in ("record_ms", "lock_ms", "dispatch_ms", "outside_ms")}
    return data


def diagnostic(batch, proof, root, cases, out, *, solver=False):
    """Replay verified binaries in their own scratch installation. No diagnostic enters the ledger."""
    require(batch.get("protocol") == 4 and not batch.get("physx"),
            "Queue diagnosis needs a single installed dependency set")
    plan = read(trends.evidence_file(batch["frozen"]))
    folder = out/"diagnostic"
    staged, _ = players.stage(folder, *(players.launch_path(root, batch, tag) for tag in "AC"),
                              trends.evidence_file(batch["frozen"]).parent, plan)
    require(staged == batch["players"], "Diagnostic player differs from the measured build")
    players.installed(folder, batch, prepare=True)
    results = []
    for run in batch["runs"]:
        case, tag = run["case"], run["version"]
        if case not in cases:
            continue
        player, source, _ = players.activate(folder, batch, case, tag, plan)
        target = folder/run["log"]
        target.mkdir()
        command = [str(player), "--program", str(source), *run["command"][3:-1], str(target/"frame.csv")]
        env = {k: v for k, v in os.environ.items() if k not in
               ("STUDIO_GPU_TRACE", "VK_LAYER_VALIDATE_SYNC", "VK_INSTANCE_LAYERS")}
        if solver:
            env.pop("STUDIO_SUBMISSION_TRACE", None)
            command.append("--profile")
        else:
            env["STUDIO_SUBMISSION_TRACE"] = "1"
        with (target/"output.log").open("wb") as stream:
            subprocess.run(command, cwd=folder, stdout=stream, stderr=subprocess.STDOUT,
                           check=True, env=env, timeout=90)
        log = (target/"output.log").read_text(encoding="utf8", errors="replace")
        require("Vulkan errors=0 warnings=0" in log and all(line in log for line in run["hardware"]),
                "Invalid device or graphics configuration")
        identity = trends.summarize(target/"frame.csv", batch["settings"], plan["cases"][case]["frames"])[1]
        require(identity == proof[case][0]["state"], "Instrumented workload no longer matches the timing pass")
        data = inspect(target/"frame.csv", batch["settings"], None if solver else log, solver=solver)
        results.append(dict(log=run["log"], command=command, output=sha(target/"output.log"), **data))
        print(run["log"], data["frames"], "submit peak", data["submit"]["submit_ms"], flush=True)
    players.installed(folder, batch)
    return results


def report(source, cases, out, trace, *, solver=False):
    path = source.resolve(strict=True)
    data = read(path)
    frozen = trends.evidence_file(data["frozen"]).parent
    proof = trends.read_batch(path, frozen, data["cpu"])
    require(not cases or set(cases) <= set(proof), "Unknown scene")
    out.mkdir(parents=True, exist_ok=False)
    runs = []
    for run in data["runs"]:
        folder = path.parent/run["log"]
        runs.append(dict(log=run["log"], case=run["case"], version=run["version"], rep=run["rep"],
                         **inspect(folder/"frame.csv", data["settings"])))
    result = dict(source=trends.source_path(path), sha256=sha(path), workload=data["workload"],
                  exclude_from_trends=True, budgetMs=data["settings"]["budgetMs"], runs=runs)
    print(len(runs), "processes", sum(r["frames"] for r in runs), "frames",
          sum(r["missed"] for r in runs), "missed", flush=True)
    if trace or solver:
        result["instrumentation"] = "solver" if solver else "submission"
        result["diagnostic"] = diagnostic(data, proof, path.parent, cases or proof.keys(), out, solver=solver)
    (out/"peaks.json").write_text(json.dumps(result, indent=2)+"\n", encoding="utf8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("results", type=Path)
    parser.add_argument("--out", required=True, type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--trace", action="store_true", help="Replay with a render submission trace")
    mode.add_argument("--solver", action="store_true", help="Replay with fixed-step PhysX GPU profiling")
    parser.add_argument("--cases", nargs="+", help="Limit only the separate diagnostic replays")
    args = parser.parse_args()
    report(args.results, args.cases, args.out.resolve(), args.trace, solver=args.solver)
