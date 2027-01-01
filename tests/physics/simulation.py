"""Independent handoff and playback audit. All runs are diagnostic, not throughput results."""
from __future__ import annotations
import argparse
import csv
import hashlib
import json
import os
import re
import statistics
import subprocess
import tempfile
import sys
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORK = Path(os.environ.get("FRAME_WORK", ROOT.parent / "engine-work"))
sys.path.insert(0, str(ROOT / "tools"))
from bench import check_publication, require, retained_fields
sys.path.insert(0, str(ROOT / "tests/integration"))
from frame_compare import compare_frames


@dataclass(frozen=True)
class Case:
    fps: int
    frames: int
    args: tuple[str, ...] = ()
    source: str = "authoring/studio.ir.json"
    shutter: bool = False
    idle: bool = False


CASES = {
    "mixed": Case(144, 160, ("--pad", "--fluid")),
    "paused": Case(90, 8, ("--time", "1.231", "--paused"), idle=True),
    "loop": Case(30, 252, ("--loop", "--prepare-loop")),
    "directed": Case(60, 143, source="creation/tidelight.ir.json"),
    "relay": Case(90, 202, ("--time", "1.107"), "creation/relay.ir.json"),
    "shutter": Case(30, 4, ("--time", ".52", "--exact", "--photo-every", "1"),
                    "creation/filigree.ir.json", shutter=True),
    "inactive": Case(30, 76, source="creation/meeting.ir.json", idle=True),
}


INTERPOLATED = {name: case for name, case in CASES.items() if not case.shutter}
INTERPOLATED.update(
    cpu=Case(60, 140, ("--cpu",)),
    device=Case(30, 65, source="creation/cascade.ir.json"),
)


def read_rows(path):
    with path.open(encoding="utf-8", newline="") as stream:
        return list(csv.DictReader(stream))


def epoch(row):
    return int(row["version"]) >> 40


def audit_timeline(data, *, pipeline, idle=False, concurrent=True):
    """Prove interval intersections, destination identity and producer counts from raw rows."""
    require(data, "empty timeline")
    overlaps, tails, issued = [], [], 0
    pending = None
    for i, row in enumerate(data):
        require(int(row["frame"]) == i, f"frame gap at {i}")
        previous = data[i - 1] if i else None
        check_publication(i, row, previous, 120)
        here = (i, epoch(row), int(row["tick"]))
        require(bool(int(row["sim_received"])) == (pending is not None), f"wrong receipt at {i}")
        if pending:
            require(here == pending, f"wrong destination at {i}")
            require(int(row["sim_steps"]) > 0, f"empty prefetch at {i}")
        pending = None
        frame, tick = int(row["sim_next_frame"]), int(row["sim_next_tick"])
        next_row = data[i + 1] if i + 1 < len(data) else None
        should = bool(pipeline and not idle and next_row and epoch(row) == epoch(next_row)
                      and int(next_row["sim_steps"]) > 0)
        require(bool(frame) == should, f"wrong prefetch decision at {i}")
        overlap, tail = int(row["sim_overlap_ns"]), int(row["sim_tail_ns"])
        start, end = int(row["sim_next_start_ns"]), int(row["sim_next_end_ns"])
        record, done = int(row["sim_record_start_ns"]), int(row["sim_record_end_ns"])
        workers, owner = int(row["sim_next_workers"]), int(row["sim_record_workers"])
        cost = int(row["sim_batch_ns"])
        batch = int(row["job_submit_dispatch_ns"])
        upload = tuple(int(row["job_submit_upload_"+k]) for k in ("start_ns", "end_ns", "workers"))
        draw = tuple(int(row["job_submit_record_"+k]) for k in ("ready_ns", "start_ns", "end_ns", "workers"))
        require(0 <= upload[0] <= upload[1] == draw[0] <= draw[1] <= draw[2] <= batch and
                upload[2] == draw[3] == 1, f"upload, readiness or owner mismatch at {i}")
        if not frame:
            require(not any((tick, overlap, tail, start, end, record, done, workers, owner, cost)),
                    f"stale counters at {i}")
            continue
        forecast = tuple(int(row["job_submit_forecast_"+k]) for k in ("start_ns", "end_ns", "workers"))
        require(cost == batch and (start, end, workers) == forecast and (record, done, owner) == draw[1:],
                f"wrong timing projection at {i}")
        pending = (frame, epoch(row), tick)
        issued += 1
        require(frame == i + 1 and tick > here[2], f"invalid sequence at {i}")
        require(0 <= start <= end <= cost and 0 <= record <= done <= cost, f"clock order at {i}")
        require(overlap == max(0, min(end, done) - max(start, record)), f"overlap at {i}")
        require(tail == max(0, end - done), f"tail at {i}")
        require(owner == 1 and workers.bit_count() == 1, f"owner affinity or duplicated batch at {i}")
        if overlap:
            require(concurrent and not workers & owner, f"impossible overlap at {i}")
        overlaps.append(overlap)
        tails.append(tail)
    require(not pending, "simulation advanced beyond final sample")
    if pipeline and not idle:
        require(issued > 0 and (not concurrent or any(overlaps)), "no measured producer overlap")
    peak = {name: max(int(r[name]) for r in data) for name in retained_fields if name in data[0]}
    return dict(frames=len(data), steps=sum(int(r["sim_steps"]) for r in data), issued=issued,
                retainedPeakBytes=peak,
                concurrent=sum(t > 0 for t in overlaps),
                overlapMedianUs=statistics.median(overlaps)/1000 if overlaps else 0,
                tailMedianUs=statistics.median(tails)/1000 if tails else 0)


def check_faults(data):
    # Corrupt one fact at a time without affecting the input file.
    for field in ("sim_next_frame", "sim_next_tick", "sim_overlap_ns", "sim_record_workers",
                  "job_submit_upload_workers", "job_submit_record_ready_ns", "job_submit_forecast_start_ns",
                  "sim_received", "sim_world", "sim_contact_host_bytes", "sim_generation", "sim_slot",
                  *(retained_fields if "sim_pinned_bytes" in data[0] else ())):
        i = next(i for i, r in enumerate(data) if int(r["sim_next_frame"]) and int(r["sim_sequence"]))
        bad = list(data)
        bad[i] = dict(data[i])
        bad[i][field] = str(int(bad[i][field]) + 1)
        try:
            audit_timeline(bad, pipeline=True)
        except ValueError:
            continue
        raise AssertionError(f"fault was not detected for {field}")


def display_faults(data):
    i = next(i for i, row in enumerate(data) if int(row["sim_display_low"]))
    for field, value in (("sim_display_low", "0"), ("sim_display_high", "0"),
                         ("sim_display_tick", "-1"), ("sim_display_fraction", "1"),
                         ("sim_display_age_ms", "0"), ("sim_display_match", "7"),
                         ("sim_blend_output_bytes", "0"), ("sim_blend_gpu_ms", "999999"),
                         ("owner", "3"), ("left_owner", "4"), ("grabbed", "1")):
        bad = {**data[i], field: value}
        try:
            check_publication(i, bad, data[i - 1], 120)
        except ValueError:
            continue
        raise AssertionError(f"missed display fault in {field}")


def check_forbidden(exe: Path):
    run = subprocess.run([exe, "--headless", "--interpolate-physics", "--exact", "--frames", "2"],
                         cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=45)
    require(run.returncode and b"--interpolate-physics requires" in run.stdout,
            "failed to reject exact interpolation")


def render(exe: Path, out: Path, case: Case, pipeline: bool, size: str, interpolate=False):
    out.mkdir(parents=True, exist_ok=False)
    cmd = [exe, "--program", ROOT / case.source, "--headless", "--validate", "--profile",
           "--fps", case.fps, "--rate", 120, "--frames", case.frames, "--size", size,
           "--workers", 4 if pipeline else 0, "--events", out / "events.jsonl",
           "--input-log", out / "input.jsonl", "--metrics", out / "metrics.csv",
           "--views", out / "views.csv", "--actors", out / "actors.csv",
           "--sequence", out / "frames", "--every", 19, *case.args]
    if pipeline:
        cmd.append("--pipeline-simulation")
    if interpolate:
        cmd.append("--interpolate-physics")
    cmd += ["--capture", out / "photos"] if case.shutter else ["--no-capture"]
    args = list(map(str, cmd))
    (out / "command.json").write_text(json.dumps(args, indent=2), encoding="utf-8")
    child = subprocess.run(args, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=360)
    (out / "run.log").write_bytes(child.stdout)
    log = child.stdout.decode("utf-8", errors="replace")
    require(not child.returncode and "Vulkan errors=0 warnings=0" in log, log[-1200:])
    require(re.search(rf"presented={case.frames} .*dropped_events=0\b", log), "dropped events or displays")
    data = read_rows(out / "metrics.csv")
    require(sum(int(r["presented"]) for r in data) == case.frames, "presentation count")
    stats = audit_timeline(data, pipeline=pipeline, idle=case.idle)
    stats['interpolated'] = sum(bool(int(r['sim_display_low'])) for r in data)
    require((interpolate and not case.idle) or not stats['interpolated'], 'unexpected presentation delay')
    if case.shutter:
        require(len(data) > case.frames and sum(int(r["exposure_writes"]) for r in data) == case.frames,
                "missing exact subsamples")
    return stats, data


def sha(p: Path):
    return hashlib.sha256(p.read_bytes()).hexdigest()


def outputs(root: Path, case: Case):
    result = {n: sha(root / n) for n in ("events.jsonl", "input.jsonl", "actors.csv", "views.csv")}
    images = sorted((root / "frames").glob("*.png"))
    require(len(images) == 2*((case.frames + 18)//19), "missing stereo pair")
    result.update({p.name: sha(p) for p in images})
    if case.shutter:
        files = sorted((root / "photos").glob("*/f*/frame.json"))
        require(len(files) == case.frames, "photo count")
        for p in files:
            info = json.loads(p.read_bytes())
            for name in ("admissionMs", "copyMs", "queueMs", "writeMs", "latencyMs"):
                info.pop(name, None)
            require(len(info["shutter"]["taps"]) == 9, "wrong exposure sample count")
            result[p.parent.name] = {"photo": info,
                                     "images": {q.name: sha(q) for q in p.parent.iterdir() if q != p}}
    return result


def compare_state(a, b):
    # Slot indices are storage locations. Receipt validation joins them to
    # publications above. The data and generation, including GPU bytes, must match.
    skip = {"sim_received", "sim_next_frame", "sim_next_tick", "sim_slot", "sim_pinned", "sim_available",
            "px_slot", "jobs_parallel", "px_sdk_timed", "gpu_start_ticks", "gpu_end_ticks", *retained_fields}
    fields = [k for k in a[0] if k not in skip and not k.startswith("job_")
              and not k.endswith(("_ns", "_ms", "_workers"))]
    for i, (ref, trial) in enumerate(zip(a, b, strict=True)):
        changed = [f for f in fields if ref[f] != trial[f]]
        # Different queue overlap can retain a different number of slots.
        # The amount per slot must still agree for every physical channel.
        for f in retained_fields:
            if (f in ref) != (f in trial):
                changed.append(f)
            elif f in ref and int(ref[f])*int(trial["sim_pinned"]) != int(trial[f])*int(ref["sim_pinned"]):
                changed.append(f)
        require(not changed, f"state diverged at {i} in {changed}")
    return len(fields)


def compare_device(exe, root, case, size, serial):
    # Require a same-binary, same-command serial rerun. Only this preexisting
    # Direct FEM/PBD case permits the sparse differences in publication.py.
    repeated = root/"repeat"
    _, duplicate = render(exe, repeated, case, False, size, True)
    compare_state(serial, duplicate)
    out = {}
    reference = outputs(root/"serial", case)
    for name in ("repeat", "overlap"):
        target = root/name
        observed = outputs(target, case)
        for key in ("events.jsonl", "input.jsonl", "views.csv", "actors.csv"):
            require(observed[key] == reference[key], f"device diverged in {key}")
        out[name] = compare_frames(root/"serial/frames", target/"frames", exact=False)
    return out


def check_producer(name, exe, root, case, size, data, predicted):
    # The direct presentation can change poses, camera targets and surface pixels.
    # Fixed simulation clocks, solved states, recorded commands and events cannot.
    plain = root/"raw"
    _, original = render(exe, plain, case, False, size)
    fields = ["tick", "version", "time_s", "sim_steps", "sim_s", "grip", "grabbed", "owner",
              "hand_table", "body_id", "left_owner", "left_grip", "sim_generation", "sim_tick"]
    fields += [f"{name}_{axis}" for name in ("target", "hand", "prop") for axis in "xyz"]
    for i, (raw, view) in enumerate(zip(original, data, strict=True)):
        drift = [key for key in fields if raw[key] != view[key]]
        require(not drift, f"{name} changed solved state {i}: {drift}")
    observed = outputs(plain, case)
    for key in ("events.jsonl", "input.jsonl"):
        require(observed[key] == predicted[key], f"{name} changed {key}")
    changed = sum(predicted[k] != observed[k] for k in predicted if k.endswith(".png"))
    if name in ("mixed", "cpu", "directed", "device"):
        require(changed > 0, f"{name} never produced a distinct stereo image")
    if case.idle:
        require(predicted == observed, f"{name} changed during pause or no simulation")
    return changed


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--studio", type=Path, default=WORK / "build/studio/bin/studio.exe")
    p.add_argument("--node", help="Check the selected TS sources and bake offline shader packages before playback.")
    p.add_argument("--out", type=Path, help="Keep raw results. Omit for an ephemeral regression run.")
    p.add_argument("--size", default="640x360")
    p.add_argument("--interpolate", action="store_true", help="Test fractional rendering and compare simulation to raw playback")
    p.add_argument("--without-solver", action="store_true", help="Require an excluded build and an inactive world")
    p.add_argument("--cases", nargs="+", choices=sorted(set(CASES) | set(INTERPOLATED)))
    args = p.parse_args()
    cases = INTERPOLATED if args.interpolate else CASES
    if not args.cases:
        args.cases = list(cases)
    if args.without_solver and (args.cases != ["inactive"] or args.interpolate):
        p.error("The excluded build only accepts the inactive presentation control")
    if any(n not in cases for n in args.cases):
        p.error("case unavailable for the chosen playback mode")
    if args.node:
        # Shader packages live outside the checked-in IR. A clean checkout has no .studio cache.
        sources = sorted({cases[name].source.removesuffix(".ir.json") + ".ts" for name in args.cases})
        subprocess.run([args.node, "authoring/build.mjs", "--check", *sources], cwd=ROOT,
                       env={**os.environ, "STUDIO_AUTHORING_OFFLINE": "1"}, check=True, timeout=120)
    if args.out:
        exercise(args, cases, args.out.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="studio-submission-") as folder:
            exercise(args, cases, Path(folder)/"result")


def exercise(args, cases, out):
    out.mkdir(parents=True, exist_ok=False)
    exe = args.studio.resolve()
    provider = exe.parent / "studio_physx.dll"
    if args.without_solver:
        require(not provider.exists() and not list(exe.parent.glob("PhysX*.dll")), "Unexpected solver payload")
    result = dict(binary=sha(exe), physics=None if args.without_solver else sha(exe.parent / "PhysX_64.dll"),
                  size=args.size, runs={})
    if provider.is_file():
        result["solverProvider"] = sha(provider)
    if args.interpolate:
        check_forbidden(exe)
    for name in args.cases:
        case = cases[name]
        a, b = out/name/"serial", out/name/"overlap"
        source = sha(ROOT / case.source)
        ref, x = render(exe, a, case, False, args.size, args.interpolate)
        trial, y = render(exe, b, case, True, args.size, args.interpolate)
        if args.without_solver:
            for directory in (a, b):
                log = (directory / "run.log").read_bytes()
                require(b"physics=inactive" in log and b"physics steps=0 " in log, "Unexpected solver traffic")
        if name == "mixed":
            check_faults(y)
        fields = compare_state(x, y)
        left, right = outputs(a, case), outputs(b, case)
        if name == "device":
            trial["devicePixels"] = compare_device(exe, out/name, case, args.size, x)
        else:
            require(left == right, f"{name} diverged in {[k for k in left if left[k] != right.get(k)]}")
        if args.interpolate:
            if name == "mixed":
                display_faults(y)
            if name == "device":
                require(any(int(v["device_steps"]) == 2 for v in y), "missing deferred pair")
            trial["changedImages"] = check_producer(name, exe, out/name, case, args.size, y, right)
        require(sha(exe) == result["binary"] and sha(ROOT / case.source) == source, "workload drift")
        result["runs"][name] = dict(source=source, fields=fields, serial=ref, pipeline=trial)
        print(name, fields, trial, flush=True)
    (out / "result.json").write_text(json.dumps(result, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
