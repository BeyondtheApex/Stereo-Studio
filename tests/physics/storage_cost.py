"""Compare two builds on one unchanged joint_world project. Keep API traces out of timings."""
import argparse
import csv
import json
import re
import shutil
import statistics
import subprocess
import sys
from pathlib import Path

from trace_allocations import compact_environment, intervals
sys.path.insert(0, str(Path(__file__).resolve().parents[1]/"native"))
from retarget_cost import COLD, ENV, N, ORDER, digest, percentile, require

TIMING = ("frame_ms", "gpu_ms", "wait_ms", "prepare_ms", "submit_ms", "px_simulate_ms",
          "px_submit_ms", "px_sdk_wait_ms", "px_sdk_gpu_ms", "px_fetch_ms", "px_lock_ms")
COUNTERS = ("frame", "time_s", "tick", "version", "actors", "draws", "device_steps",
            "host_steps", "px_tick", "px_submits", "px_solve_submits", "px_publish_submits",
            "px_pose_bytes", "px_snapshot_bytes", "px_host_bytes", "render_upload_bytes",
            "render_readback_bytes", "sim_blend_output_bytes")


def run(root, source, host, label, *, audit=False, trace=False):
    folder = root/label
    folder.mkdir()
    launch = folder/"launch.json"
    shutil.copyfile(source/("track-audit" if audit else "track")/"launch.json", launch)
    env = compact_environment(folder, dict(ENV, STUDIO_SUBMISSION_TRACE="1")) if trace else ENV
    with (folder/"host.log").open("wb") as log:
        subprocess.run([host, launch], cwd=folder, env=env, stdout=log, stderr=subprocess.STDOUT,
                       timeout=120, check=True)
    return folder


def profile(folder, *, verify=False):
    log = (folder/"host.log").read_text(encoding="utf8", errors="replace")
    submits = re.findall(r"^gpu_submit .*?source=(\w+).*?point=(\d+) ", log, re.M)
    first = next(i for i, (source, _) in enumerate(submits) if source == "render")
    require([int(point) for source, point in submits[first:] if source == "render"]
            == list(range(first+1, first+N+1)), "Expected contiguous render submissions")
    # The marker closing frame zero begins the first measured interval.
    # No setup or teardown calls enter the 1..N-1 counts.
    with (folder/"api.txt").open(encoding="utf-8-sig") as api:
        events = list(intervals(api, marker="vkQueueSubmit2", skip=first))
    require(len(events) == N-1, "GPU trace did not match the display interval")
    if verify:
        with (folder/"allocations.csv").open(encoding="utf-8-sig", newline="") as source:
            require(events == [{k:int(v) for k,v in row.items()} for row in csv.DictReader(source)],
                    "Allocation summary differs from the Vulkan API trace")
    else:
        with (folder/"allocations.csv").open("w", newline="") as out:
            table = csv.DictWriter(out, fieldnames=events[0].keys())
            table.writeheader()
            table.writerows(events)
    fields = ("allocations", "frees", "binds", "pipelines")
    return dict(totals={key: sum(e[key] for e in events) for key in fields},
                growth=[dict(frame=e["tick"], **{k: e[k] for k in fields}) for e in events if e["binds"]])


def read(folder):
    log = (folder/"host.log").read_text(encoding="utf8", errors="replace")
    require("Vulkan errors=0 warnings=0" in log and "validation=0" in log
            and f"rendered={N} presented={N}" in log and "physics=direct " in log
            and "start extent=1920x1080x2 shadow=1024 rate=120" in log, str(folder))
    def counters(prefix):
        sample = next(line for line in log.splitlines() if line.startswith(prefix))
        return {k:int(v) for k, v in re.findall(r"(\w+)=(\d+)", sample)}
    host = counters("host_interval ")
    with (folder/"frames.csv").open(encoding="utf-8-sig") as f:
        all_frames = list(csv.DictReader(f))
    require(len(all_frames) == N and host["first"] == COLD and host["frames"] == N-COLD and
            all(int(r["frame"]) == i and int(r["tick"]) == i*120//90 and int(r["actors"]) == 2 and
                int(r["host_steps"]) == int(r["px_host_bytes"]) == int(r["render_readback_bytes"]) == 0
                for i,r in enumerate(all_frames)), str(folder))
    seq = [tuple(r[k] for k in COUNTERS) for r in all_frames]
    rows = all_frames[COLD:]
    samples = {k:percentile([float(r[k]) for r in rows], .95) for k in TIMING}
    samples.update({k:host[k]/len(rows) for k in ("main_cycles","process_cycles")})
    samples.update({k:host[k] for k in ("page_faults","final_private_bytes","final_resident_bytes")})
    samples.update({"vma_"+k:v for k,v in counters("vma point=retired ").items()})
    slow = max(rows, key=lambda row:float(row["frame_ms"]))
    samples.update(frame_max_ms=float(slow["frame_ms"]), frame_p99_ms=percentile(
        [float(r["frame_ms"]) for r in rows], .99))
    for part, frame in (("all", all_frames), ("steady", rows)):
        samples[part+"_reserve"] = sum(float(r["frame_ms"]) > .7*1000/90 for r in frame)
        samples[part+"_late"] = sum(float(r["frame_ms"]) > 1000/90 for r in frame)
    return seq, samples, all_frames, int(slow["frame"])


def report(root):
    spec = json.loads((root/"subject.json").read_text())
    result = dict(subject=spec, samples={}, comparisons={}, slowest={}, traces={}, views={})
    for tag in ("before", "after"):
        folder = root/(tag+"-trace")
        result["traces"][tag] = profile(folder)
        images = {p.name:digest(p) for p in (root/(tag+"-audit")/"layers").glob("*.png")}
        require(len(images) == 2*((N-1)//90+1), "Missing stereo proof")
        result["views"][tag] = images
    require(result["views"]["before"] == result["views"]["after"], "Stereo output changed")
    reference = None
    # The same growth frames, determined by the original API trace only.
    growth = [r["frame"] for r in result["traces"]["before"]["growth"] if r["allocations"]]
    require(growth, "Original run has no transient allocation to compare")
    result["growth"] = {}
    for i, order in enumerate(ORDER):
        for letter in order:
            label = letter+str(i)
            seq, measurements, rows, worst = read(root/label)
            if reference is None:
                reference = seq
            require(seq == reference, f"Changed work, time, transfer or submission in {label}")
            measurements["growth_peak_ms"] = max(float(rows[j]["frame_ms"]) for j in growth)
            measurements["growth_sum_ms"] = sum(float(rows[j]["frame_ms"]) for j in growth)
            result["samples"][label] = measurements
            result["slowest"][label] = worst
            result["growth"][label] = {str(j): {k:float(rows[j][k]) for k in TIMING} for j in growth}
    for field in next(iter(result["samples"].values())):
        a,b,c = [[result["samples"][letter+str(i)][field] for i in range(len(ORDER))] for letter in "ABC"]
        result["comparisons"][field] = dict(A=statistics.median(a), B=statistics.median(b), C=statistics.median(c),
            delta=statistics.median(z-(x+y)/2 for x,y,z in zip(a,b,c)), repeat=max(abs(x-y) for x,y in zip(a,b)))
    result["totals"] = {k:{ch:sum(r[k] for name,r in result["samples"].items() if name.startswith(ch))
                        for ch in "ABC"} for k in ("steady_late","steady_reserve","all_late","all_reserve")}
    print({k:v["totals"] for k,v in result["traces"].items()}, result["totals"])
    print("Slowest frames", result["slowest"])
    print("Frame P95", result["comparisons"]["frame_ms"], "peak", result["comparisons"]["frame_max_ms"])
    (root/"results.json").write_text(json.dumps(result,indent=2))


def binary(host):
    paths = [host, *host.parent.glob("*.dll")]
    return {p.name:digest(p) for p in paths}


def content(host):
    return {str(p.relative_to(host.parent)):digest(p) for d in ("assets","spv") for p in
            (host.parent/d).rglob("*") if p.is_file()}


def measure(root, source, before, after):
    reference = json.loads((source/"subject.json").read_text())
    require(reference["world"] and reference["frames"] == N and reference["warmup"] == COLD, "Use --world")
    def verify():
        for name,expected in reference["assets"].items():
            require(digest(source/name)==expected, name)
        assets = content(before)
        require(assets and assets == content(after), "Changed renderer assets or shader binaries")
        return dict(before=binary(before), after=binary(after), content=assets, workload=reference,
                    audit=digest(source/"track-audit"/"launch.json"), order=ORDER)
    subject = verify()
    root.mkdir()
    (root/"subject.json").write_text(json.dumps(subject,indent=2))
    for tag,player in (("before",before),("after",after)):
        run(root,source,player,tag+"-audit",audit=True)
        run(root,source,player,tag+"-trace",trace=True)
    for i,order in enumerate(ORDER):
        for ch in order:
            print(ch+str(i), flush=True)
            run(root,source,after if ch=="C" else before,ch+str(i))
    require(subject == verify(), "A build or workload changed during the test")
    report(root)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("root",type=Path)
    cli.add_argument("--source",type=Path, help="Completed tests/native/retarget_cost.py --world folder")
    cli.add_argument("--before",type=Path)
    cli.add_argument("--after",type=Path)
    cli.add_argument("--report",action="store_true")
    args = cli.parse_args()
    if args.report:
        report(args.root.resolve())
    elif args.source and args.before and args.after:
        measure(args.root.resolve(),args.source.resolve(),args.before.resolve(),args.after.resolve())
    else:
        cli.error("Supply --source, --before, --after or --report")
