"""Balanced comparison of cast topology replacements at matched, complete frames."""
import argparse
import math
import re
from pathlib import Path
from statistics import median

import scene_stream as replay
from scene_stream import players, scene_replay, scale, write, w, calls

LIMIT = 1000 / 90
SIDES = ("base", "repeat", "candidate")
WARM = [(-1, role) for role in ("base", "candidate")]
SCHEDULE = [(turn, role) for turn, order in enumerate(scale.ORDERS) for role in order]
TRANSFER = ("geometry_bytes", "texture_bytes", "buffer_copies", "image_copies",
            "frame_allocations", "frame_reused", "frame_new_bytes", "frame_peak_bytes",
            "geometry_staged_bytes", "geometry_copied_bytes", "copy_commands")
STAGES = ("read_ms", "queue_ms", "decode_ms", "stage_ms", "dispatch_ms", "commit_ms")


def package(out, candidate, oracle, baseline):
    proof = w.read(oracle / "verification.json")
    original, inputs = replay.validate(oracle, proof)["installed"]
    prior = baseline.resolve() if baseline else original
    before, after = players.player(prior), players.player(candidate)
    # This paused scene does not activate a solver. Install all of the new
    # runtime files identically for both executables and retain both origins.
    changes = {k for k in set(before) | set(after) if before.get(k) != after.get(k)}
    allowed = {"studio.exe", scene_replay.SOLVER, *players.PHYSX}
    w.require(changes <= ({"studio.exe"} if baseline else allowed), "Unmatched shaders or dependencies")
    oracle_files = players.player(original)
    w.require(all(oracle_files.get(k) == v for k,v in before.items() if k not in allowed),
              "Baseline no longer matches the verified shader package")
    runtimes = {}
    for role, source in (("base", prior), ("candidate", candidate)):
        files = runtimes[role] = dict(after, **{"studio.exe": w.sha(source)})
        for key, digest in files.items():
            src = source if key == "studio.exe" else candidate.parent / key
            players.copy_checked(src, out / role / "bin" / key, digest)
    plan = w.validate(inputs)
    for name, digest in plan["inputs"].items():
        players.copy_checked(inputs / name, out / "inputs" / name, digest)
    players.copy_checked(inputs / "workload.json", out / "inputs/workload.json", w.sha(inputs / "workload.json"))
    return dict(runtimes=runtimes, origins=dict(base=before, candidate=after), workload=w.identity(plan),
                work=proof["work"], runs=[])


def validate(root, proof):
    plan = w.validate(root / "inputs")
    w.require(w.identity(plan) == proof["workload"], "Cast input changed")
    installed = {k: players.player(root / k / "bin/studio.exe") for k in ("base", "candidate")}
    w.require(installed == proof["runtimes"], "Runtime changed")
    players.check_components(dict(A=installed["base"], B=installed["base"], C=installed["candidate"]), None)
    return plan


def inspect(folder, role, sample, timing):
    for name, digest in sample["files"].items():
        w.require(w.sha(folder / name) == digest, "Output changed")
    w.require([w.sha(folder / n) for n in ("active.png", "active-right.png")] == sample["shots"],
              "Image changed")
    lines = (folder / "playback.log").read_text(encoding="utf8").splitlines()
    def records(prefix):
        return [dict(re.findall(r"(\w+)=(\S+)", line)) for line in lines if line.startswith(prefix + "=")]
    w.require(records("asset_load_ms") == sample["versions"] and records("reload") == sample["reports"]
              and records("asset_release") == sample["releases"] and
              sample["cuts"] == [0] + [int(row["frame"]) for row in sample["reports"]],
              "Changed installation receipts or frame indices")
    device, = [line for line in lines if line.startswith("device=")]
    device, debug = device.rsplit(" validation=", 1)
    w.require(int(debug) == (not timing) and sample["validation"] != timing, "Wrong instrumentation")
    w.require("raster_samples=4 depth_resolve=min" in lines and
              any(s.startswith("start extent=1920x1080x2 shadow=1024 rate=120 ") and
                  "physics=inactive frames=1024" in s for s in lines), "Different task")
    rows = list(scale.read_csv(folder / "frames.csv"))
    scene_replay.check_clocks(rows)
    w.require([i for i,row in enumerate(rows) if i == 0 or
               (int(row["version"]) >> 40) != (int(rows[i-1]["version"]) >> 40)] == sample["cuts"],
              "Discontinuous installation epoch")
    cuts = sample["cuts"][1:]
    w.require(len(rows) == 1024 and len(cuts) == 3 and cuts[-1] + 8 < len(rows) and
              all(c - p >= 16 for c, p in zip(cuts, sample["cuts"])), "Incomplete replacement windows")
    # Wall-clock saves can complete on different frame numbers. Compare exactly
    # eight complete submissions on either side of each published change.
    windows = [rows[c-8:c+8] for c in cuts]
    work = dict(device=device, shots=sample["shots"], sizes=list(sample["sizes"]),
                versions=[[int(v[k]) for k in TRANSFER] for v in sample["versions"]],
                submissions=[[[int(r["actors"]), int(r["draws"]), int(r["render_upload_bytes"]),
                               int(r["render_readback_bytes"]), int(r["sim_steps"])] for r in group]
                             for group in windows])
    if role == "candidate":
        w.require(len(sample["releases"]) == (3 if sample["workers"] else 0), "No page retirements")
    timings = []
    for cut, group, change, version in zip(cuts, windows, sample["reports"], sample["versions"][1:], strict=True):
        def frame(key):
            return [float(r[key]) for r in group]
        times = frame("frame_ms")
        stages = {k:float(change[k]) for k in STAGES}
        elapsed = (int(group[-1]["frame_start_ns"]) - int(group[0]["frame_start_ns"])) / 1e6 + times[-1]
        timings.append(dict(**stages, ready_ms=sum(stages.values()), frame=times[8],
            gpu=frame("gpu_ms")[8], drain=float(version["drain_ms"]), wait=frame("wait_ms")[8],
            elapsed=elapsed, p50=median(times), worst=max(times), misses=sum(t > LIMIT for t in times),
            gpu_worst=max(frame("gpu_ms")), pre_worst=max(times[:8]), post_worst=max(times[9:]),
            peak_commit=sample["host"]["peak_commit_bytes"], peak_resident=sample["host"]["peak_working_set_bytes"]))
    return work, timings


def run(root, out, proof, schedule, timing):
    plan = validate(root, proof)
    for turn, role in schedule:
        key = "base" if role == "repeat" else role
        workers = 0 if turn == -2 else 4
        dest = out / f"run-{turn:02}-{role}"
        dest.mkdir()
        program = root / key / "bin/studio.exe", root / "inputs"
        sample = replay.resize(dest, {role:program}, {role:plan}, proof, measure=timing, workers=workers)[role]
        work, _ = inspect(dest / role, role, sample, timing)
        w.require(proof.setdefault("windows", work) == work, "Load or quality changed between replacements")
        proof["runs"].append(dict(turn=turn, role=role, directory=dest.name, digest=w.sha(dest / "resize.json")))
        write(out / ("measurements.json" if timing else "verification.json"), proof)


def review(root, proof, *, timing):
    order = WARM + SCHEDULE if timing else [(0, "base"), (0, "candidate"), (-2, "candidate")]
    w.require([(s["turn"], s["role"]) for s in proof["runs"]] == order, "Incomplete sequence")
    observations = {key:[] for key in SIDES}
    for run in proof["runs"]:
        role = run["role"]
        directory = root / run["directory"]
        w.require(run["digest"] == w.sha(directory / "resize.json"), "Changed evidence")
        sample = w.read(directory / "resize.json")[role]
        work, times = inspect(directory / role, role, sample, timing)
        scale.check_start(proof["work"]["cast"], sample["versions"][0], role)
        w.require(sample["workers"] == (0 if run["turn"] == -2 else 4) and work == proof["windows"],
                  "Workload changed")
        if run["turn"] >= 0:
            observations[role].append(times)
    return observations


def summary(out):
    api = (out / "api.json").is_file()
    proof = w.read(out / ("api.json" if api else "measurements.json"))
    root = Path(proof["verified"])
    w.require(w.sha(root / "verification.json") == proof["verification"], "Verification changed")
    verification = w.read(root / "verification.json")
    validate(root, verification)
    review(root, verification, timing=False)
    if api:
        w.require(proof["runs"] == audit_api(out, verification), "API trace changed")
        return
    w.require(all(proof[k] == v for k,v in verification.items() if k != "runs"), "Invalid measurement inputs")
    data = review(out, proof, timing=True)
    report = {}
    for name, phases in (("grow", (0,2)), ("shrink", (1,)), ("all", (0,1,2))):
        group = report[name] = {}
        for field in data["base"][0][0]:
            a,b,c = [[median(row[n][field] for n in phases) for row in data[side]] for side in SIDES]
            main = [z-x for x,z in zip(a,c,strict=True)]
            twin = [z-y for y,z in zip(b,c,strict=True)]
            group[field] = dict(base=median(a), repeat=median(b), candidate=median(c), paired=median(main),
                twin=median(twin), noise=median(abs(x-y) for x,y in zip(a,b,strict=True)),
                bothLower=sum(x<0 and y<0 for x,y in zip(main,twin,strict=True)))
        group["over"] = {side:sum(row[i]["frame"] > LIMIT for row in data[side] for i in phases) for side in SIDES}
        group["frames"] = {}
        for side in SIDES:
            times = sorted(row[i]["frame"] for row in data[side] for i in phases)
            group["frames"][side] = dict(n=len(times), median=median(times),
                p95=times[math.ceil(.95*len(times))-1], p99=times[math.ceil(.99*len(times))-1],
                worst=times[-1], overReserve=sum(x > .7*LIMIT for x in times), overBudget=group["over"][side])
        print(name, group["frame"], group["over"])
    write(out / "summary.json", dict(rounds=report, observations=data))


def trace(root, out, proof):
    plan = validate(root, proof)
    for role in ("base", "candidate"):
        path = out / (role + "-trace")
        path.mkdir()
        program = root / role / "bin/studio.exe", root / "inputs"
        replay.resize(path, {role:program}, {role:plan}, proof, measure=True, dump=path/role)
    write(out / "api.json", dict(verified=str(root), verification=w.sha(root / "verification.json"),
                                 runs=audit_api(out, proof)))


def audit_api(out, proof):
    # The number of actors changes with real save times. Match the same
    # complete submission windows, and check the synchronization and copy
    # counts independently of the variable total number of draws.
    runs = {}
    for role in ("base", "candidate"):
        path = out / (role + "-trace")
        folder = path / role
        sample = w.read(path / "resize.json")[role]
        identity, _ = inspect(folder, role, sample, True)
        w.require(identity == proof["windows"], "Changed output in API trace")
        counts = calls(folder)
        lines = (folder / "playback.log").read_text(encoding="utf8").splitlines()
        submissions = [dict(re.findall(r"(\w+)=(\S+)", line)) for line in lines if line.startswith("gpu_submit ")]
        points = [int(row["point"]) for row in submissions if row["source"] == "skin-update"]
        w.require(points == [int(v["skin_point"]) for v in sample["versions"] if int(v["skin_point"])],
                  "Missing skin transfer receipt")
        w.require(counts["vkQueueSubmit2"] == len(submissions) and
                  all(int(row["result"]) == 0 for row in submissions), "Unaccounted submission")
        runs[role] = dict(sample=sample, calls=dict(counts), points=points, dump=w.sha(folder / "api.txt"))
    a, b = (runs[role]["calls"] for role in ("base", "candidate"))
    cold = proof["work"]["cast"]["cold"]["buffer_submits"]
    saved = 0
    if isinstance(cold, dict):
        for role, observation in runs.items():
            scale.check_start(proof["work"]["cast"], observation["sample"]["versions"][0], role)
        saved = int(cold["base"]) - int(cold["candidate"])
    for key in ("vkQueueSubmit2", "vkCmdCopyBuffer", "vkCmdCopyImageToBuffer", "vkCmdCopyBufferToImage",
                "vkCmdDispatch", "vkDeviceWaitIdle", "vkQueueWaitIdle", "vkCreateBuffer"):
        expected = saved if key == "vkQueueSubmit2" else 0
        w.require(a.get(key,0) - b.get(key,0) == expected, "Unexpected API difference in " + key)
    for key in ("vkAllocateMemory", "vkMapMemory", "vkGetSemaphoreCounterValue"):
        w.require(b.get(key,0) <= a.get(key,0), "Higher cost in " + key)
    transfers = len(runs["candidate"]["points"]) - len(runs["base"]["points"])
    w.require(a["vkWaitSemaphores"] - b["vkWaitSemaphores"] >= transfers + saved, "Unexpected host waits")
    print("Submission counts matched, waits", a["vkWaitSemaphores"], b["vkWaitSemaphores"])
    return runs


def main():
    p = argparse.ArgumentParser(description=__doc__)
    choice = p.add_mutually_exclusive_group(required=True)
    choice.add_argument("--verify", action="store_true")
    choice.add_argument("--api", action="store_true")
    choice.add_argument("--measure", action="store_true")
    choice.add_argument("--summarize", action="store_true")
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--candidate", type=Path)
    p.add_argument("--base", type=Path, help="Optional updated baseline with identical shaders and DLLs")
    p.add_argument("--oracle", type=Path)
    p.add_argument("--verified", type=Path)
    args = p.parse_args()
    out = args.out.resolve()
    if args.summarize:
        return summary(out)
    out.mkdir(parents=True)
    if args.verify:
        proof = package(out, args.candidate.resolve(), args.oracle.resolve(), args.base)
        run(out, out, proof, [(0, "base"), (0, "candidate"), (-2, "candidate")], False)
        review(out, proof, timing=False)
    else:
        root = args.verified.resolve()
        proof = w.read(root / "verification.json")
        review(root, proof, timing=False)
        if args.api:
            return trace(root, out, proof)
        proof.update(verified=str(root), verification=w.sha(root / "verification.json"), runs=[])
        run(root, out, proof, WARM + SCHEDULE, True)


if __name__ == "__main__":
    main()
