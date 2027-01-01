"""Reorder views of the existing GPU counter without restarting its world."""
import argparse
import copy
import csv
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import threading
from playback import ROOT, SCENES, require, run, watch_frames


def watch(args, env, publish, edits, log, frames, legacy=False):
    step, cuts, reports = 0, [], []
    with log.open("w", encoding="utf8") as trace, subprocess.Popen(
            args, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            encoding="utf8", errors="replace", env=env) as child:
        watchdog = threading.Timer(160, child.kill)
        watchdog.start()
        try:
            for line in child.stdout:
                trace.write(line)
                if line.startswith("start extent="):
                    publish(edits[0][0])
                elif line.startswith(("Kept previous program.", "reload=")):
                    failure = edits[step][1]
                    if failure:
                        require(line.startswith("Kept previous program.") and failure in line, line)
                    else:
                        report = dict(re.findall(r"(\w+)=([^ ]+)", line.strip()))
                        expected = len(cuts)+2 if legacy else 1
                        require(int(report["reload"])==step+1 and int(report["epoch"])==expected, line)
                        if not legacy:
                            require(report.get("outputs")=="1" and report.get("constants")=="0", line)
                        cuts.append(int(report["frame"]))
                        reports.append(report)
                    step += 1
                    if step < len(edits):
                        publish(edits[step][0])
            require(child.wait()==0, "Output reconfiguration failed")
        except BaseException:
            if child.poll() is None:
                child.kill()
            raise
        finally:
            watchdog.cancel()
    trace = log.read_text(encoding="utf8")
    require("Vulkan errors=0 warnings=0" in trace, "Vulkan diagnostics")
    require(step==len(edits) and cuts==sorted(set(cuts)) and cuts[-1]<frames-1, "Missing edits")
    return trace, cuts, reports


def exercise(player, node, output, legacy, route_count, algorithm_count=0):
    live = output / "live.ir.json"
    run(node, ROOT/"authoring/build.mjs", SCENES/"geometry.ts", "--out", live)
    doc = json.loads(live.read_bytes())
    doc.pop("views", None)

    def plan(name, source="Views.ts"):
        key, path = output/"case.txt", output/f"{name}.ir.json"
        key.write_text(name, encoding="utf8")
        run(node, ROOT/"authoring/build.mjs", ROOT/"tests/gpu"/source, "--out", path,
            "--asset", "case="+str(key))
        return json.loads(path.read_bytes())["outputs"]

    native, extra = plan("native"), plan("extra")
    flipped = copy.deepcopy(native)
    flipped["pipelines"][0].update(grouping="strict", groups=[{"views": ["right", "left"]}])
    broken = copy.deepcopy(flipped)
    broken["bindings"][1]["targetLayer"] = 0
    split = copy.deepcopy(extra)
    split["pipelines"][0]["grouping"] = "disabled"
    # Materializing orbit once changes the attachment class. All subsequent
    # mirror / camera changes leave the attachment class and producers alone.
    center = copy.deepcopy(extra)
    orbit = next(b for b in center["bindings"] if b["target"] == "orbit")
    orbit.update(conversion="present")
    mirror = copy.deepcopy(center)
    orbit = next(b for b in mirror["bindings"] if b["target"] == "orbit")
    orbit.update(pipeline="head", view="left")
    orbit.pop("sourceLayer", None)
    conflict = copy.deepcopy(mirror)
    conflict["bindings"].append(copy.deepcopy(orbit))
    edits = [(broken, "conflicting destination"), (flipped, None), (split, None), (extra, None),
             (center, None), (mirror, None), (conflict, "conflicting destination"), (center, None), (native, None)]
    if route_count:
        edits = [(mirror, None), (center, None)] * (route_count // 2)
    elif not legacy:
        # Changing one algorithm is a producer edit. Never replace its
        # shared simulation or counter, even across a rejected graph.
        local = plan("algorithm-mixed", "Algorithms.ts")
        unshadowed = plan("algorithm-all", "Algorithms.ts")
        cycle = copy.deepcopy(unshadowed)
        nodes = cycle["pipelines"][1]["nodes"]
        next(n for n in nodes if n["id"]=="tone")["inputs"] = ["tone"]
        if algorithm_count:
            edits = [(unshadowed, None), (local, None)] * (algorithm_count // 2)
        else:
            edits[-1:-1] = [(local, None), (cycle, "Graph cycle"), (unshadowed, None), (local, None)]
    # Leave time for the file watcher even when the headless GPU is idle.
    timed = route_count or algorithm_count
    frames = max(1536, 192 * timed) if timed else watch_frames(1536, len(edits))
    metrics = output/"frames.csv"

    def publish(spec):
        doc["outputs"] = spec
        pending = live.with_suffix(".next")
        pending.write_text(json.dumps(doc), encoding="utf8")
        pending.replace(live)

    publish(center if route_count else local if algorithm_count else native)
    base = [str(player), "--program", str(live), "--headless", "--no-capture",
            "--workers", "4", "--parallel-frame", "--fps", "90", "--rate", "120",
            "--size", "448x252", "--shadow", "256"]
    env = os.environ.copy()
    env.pop("STUDIO_GPU_TRACE", None)
    if not timed:
        env["STUDIO_GPU_TRACE"] = "1"
        base.append("--validate")
    args = [*base, "--watch", "--frames", str(frames), "--metrics", str(metrics),
            "--shot", str(output/"live.png")]
    log = output/"watch.log"
    trace, cuts, reports = watch(args, env, publish, edits, log, frames, legacy)
    if timed:
        require("validation=0" in trace and "gpu_outputs " not in trace, "Diagnostics in timing run")
        (output/"edits.json").write_text(json.dumps(reports, indent=2)+"\n", encoding="utf8")
    else:
        geometry = re.findall(r"gpu_geometry frame=(\d+) uploads=(\d+) peak_bytes=(\d+) readback_bytes=(\d+)", trace)
        # The persistent counter has one 4-byte initial value. No edit may re-upload it.
        require(len(geometry)==frames and all(int(s[0])==i and int(s[1])==(4 if i==0 else 0)
                                              and int(s[3])==0 for i,s in enumerate(geometry)),
                "Unexpected persistent counter transfer or duplicate dispatch")
        graphs = re.findall(r"gpu_outputs frame=(\d+) pipelines=(\d+) views=(\d+) batches=(\d+) "
                            r"submissions=1 [^\n]*?output_draws=(\d+)", trace)
        require(len(graphs)==frames, "Lost or duplicated presentation")
        require(trace.count("gpu_output_rebind ")==(0 if legacy else 2), "Wrong in-place route count")
        if not legacy:
            compatible = re.findall(r"gpu_algorithm_rebind batches=(\d+) invalidated=(\d+)", trace)
            require(compatible==[("3","2"),("3","2")], f"Unexpected algorithm activations {compatible}")
        expected = [(1,2,1,0),(1,2,1,0),(2,3,3,0),(2,3,2,0)] + [(2,3,2,1)] * 3
        if not legacy:
            expected.extend([(3,5,3,0)] * 3)
        expected.append((1,2,1,0))
    with metrics.open(encoding="utf-8-sig", newline="") as source:
        rows = list(csv.DictReader(source))
    require(len(rows)==frames, "Missing metrics")
    revision, first = 0, 0
    for i, row in enumerate(rows):
        if i in cuts:
            revision += 1
            if legacy:
                first = i
        epoch = revision+1 if legacy else 1
        if not timed:
            require(tuple(map(int, graphs[i]))==(i,*expected[revision]), f"Wrong grouping on frame {i}")
        require(int(row["version"])==((epoch<<40)|i) and row["presented"]=="1", row)
        require(int(row["tick"])==(i-first)*120//90, f"Clock jump on frame {i}")
    if algorithm_count:
        draws = [int(rows[cut]["draws"]) for cut in cuts]
        require(len(set(draws[::2]))==len(set(draws[1::2]))==1 and draws[0]<draws[1],
                f"Algorithm edits did not alternate shadow demand {draws}")
    elif not legacy and not route_count:
        # A graph with no requesting pipeline must drop its shared shadow.
        draws = [int(rows[cut]["draws"]) for cut in cuts[-4:-1]]
        require(draws[0] == draws[2] > draws[1], f"Algorithm replay did not change shared work {draws}")
    if legacy:
        # The frozen player restarted the physical epoch while retaining
        # the persistent GPU counter. Recreate those independent clocks.
        tick = doc["compute"]["buffers"][0]
        require(tick["name"]=="tick" and tick["words"]==[0], "Counter schema changed")
        tick["words"] = [first]
        publish(native)
    run(*base, "--frames", frames-first, "--shot", output/"reference.png")
    for eye in ("", "-right"):
        require((output/f"live{eye}.png").read_bytes()==(output/f"reference{eye}.png").read_bytes(),
                f"Persistent GPU counter or view binding changed {eye}")
    print("Output edits", cuts, "frames", frames, "legacy", legacy, "both eyes match fresh run")


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--player", type=Path, required=True)
    p.add_argument("--node", default=shutil.which("node"))
    p.add_argument("--output", type=Path)
    p.add_argument("--legacy", action="store_true")
    timed = p.add_mutually_exclusive_group()
    timed.add_argument("--route-count", type=int, default=0, help="Even number of isolated binding edits, diagnostics off")
    timed.add_argument("--algorithm-count", type=int, default=0, help="Even number of local algorithm edits, diagnostics off")
    args = p.parse_args()
    count = args.route_count or args.algorithm_count
    if count and (args.legacy or count not in range(2, 33, 2)):
        p.error("Timed edits need an even number in [2,32] and a player preserving world state")
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
        exercise(args.player.resolve(), args.node, args.output.resolve(), args.legacy, args.route_count, args.algorithm_count)
    else:
        with tempfile.TemporaryDirectory(prefix="output-reload-") as folder:
            exercise(args.player.resolve(), args.node, Path(folder), args.legacy, args.route_count, args.algorithm_count)
