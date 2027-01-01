"""Compare time spent adopting a changed cast. Freeze the graphs, assets and player libraries first."""
import argparse
import csv
import json
import math
from pathlib import Path
import re
import shutil
from statistics import median
from tempfile import TemporaryDirectory
from types import SimpleNamespace

from crowd import bake, render, switching, verify_switch
from measure import stats
from player import engine, save, snapshot
from player_cost import BASE, ORDER, digest, normalized, require

SIZE = (2, 16)
BUILDS = ("reference", "candidate")
WINDOW = 32
CLOCKS = ("record_submit_ms", "wait_ms", "gpu_ms")


def player(root, build):
    return SimpleNamespace(player=root/build/"studio.exe")


def identity(root):
    files = [root/"studio.glb", root/"studio.face.json"]
    modules = set()
    for n in SIZE:
        plan = root/f"{n}.ir.json"
        files += [plan, root/f"{n}.bindings.json"]
        graph = json.loads(plan.read_bytes())["pipelines"][0]["graph"]
        require(all(item["readback"] for item in graph["outputs"]), "Unverified diagnostic outputs")
        for step in graph["steps"]:
            modules.update(value["module"] for value in step.values() if isinstance(value, dict) and "module" in value)
    for key in sorted(modules):
        module = root/".studio"/"renderer"/(key+".spv")
        require(digest(module) == key, "Mismatched shader")
        files.append(module)
    require(len(modules) == 3, modules)
    dlls = None
    for build in BUILDS:
        exe = player(root, build).player
        bins = sorted(exe.parent.glob("*.dll"))
        current = {p.name: digest(p) for p in bins}
        require(current and (dlls is None or dlls == current), "Different DLLs")
        dlls = current
        files.extend([exe, *bins])
    hashes = {p.relative_to(root).as_posix(): digest(p) for p in files}
    require(hashes["reference/studio.exe"] != hashes["candidate/studio.exe"], "Expected different players")
    return normalized(dict(files=hashes, order=ORDER, base=BASE, window=WINDOW))


def records(root, name, frames, *, hold=False):
    log, metrics = root/(name+".log"), root/(name+".csv")
    lines = log.read_text(encoding="utf8").splitlines()
    device, = [line for line in lines if line.startswith("device=")]
    require("validation=0" in device and any(line.startswith("Vulkan errors=0 warnings=0") for line in lines),
            "Unexpected validation cost or failed device diagnostics")
    require(any(line.startswith(f"renderer frames={frames} programs=1 submissions={frames} ") and
                f" exports={16 if hold else 2} " in line for line in lines),
            "Missing or incomplete player run")
    input_line, = [line for line in lines if line.startswith("renderer_inputs ")]
    costs = dict(word.split("=", 1) for word in input_line.split()[1:])
    events, owner = [], None
    for line in lines:
        if not line.startswith("renderer_watch "):
            continue
        fields = {k:int(v) for k,v in re.findall(r"(\w+)=(\d+)", line)}
        if " ready " in line:
            require(owner is None, "Repeated startup")
            owner = fields["installation"]
            continue
        action = "installed" if len(events) % 2 else "rejected"
        require(owner is not None and fields.get(action) == len(events)+1 and
                (owner == fields["installation"]) == (action == "rejected") and
                frames > fields["frame"] > (events[-1]["frame"] if events else 0), line)
        owner = fields["installation"]
        if action == "installed":
            require(fields["retained_sources"] == 0, line)
        else:
            require("Incompatible character stream cast.jointWorld" in line, line)
        events.append(dict(outcome=action, frame=fields["frame"], installation=owner))
    require(len(events) == (2 if hold else 4), events)
    rows = list(csv.DictReader(metrics.read_text(encoding="utf8").splitlines()))
    require(len(rows) == int(costs["samples"]) == frames, len(rows))
    for i, row in enumerate(rows):
        require(int(row["frame"]) == i and int(row["submissions"]) == 1 and
                (not i or not int(row["pipeline_builds"])), row)
        require(all(math.isfinite(float(row[k])) and float(row[k]) >= 0 for k in CLOCKS)
                and min(float(row[k]) for k in (CLOCKS[0], CLOCKS[2])) > 0, row)
    return device, events, costs, rows


def workload(rows, phases, events):
    # Compare every record outside the timed windows too. Original startup
    # is the only time two pipelines should be created instead of found.
    limits = [0] + [e["frame"] for e in events if e["outcome"] == "installed"] + [len(rows)]
    for n in range(len(limits)-1):
        phase = phases["grow" if n%2 else "shrink"]
        start, end = limits[n:n+2]
        for index in range(start, end):
            work = phase[min(index-start, 2)]
            if index == 0:
                work = dict(work, pipeline_builds=2, pipeline_hits=1)
            require(all(int(rows[index][k]) == v for k,v in work.items()), ("GPU work changed", index))


def evidence(root, build, name, proof):
    device, events, costs, rows = records(root, name, 7200)
    verify_switch(root/name, *proof, events, costs, rows, build == "candidate")
    current = len(rows)-events[-1]["frame"]
    require(int(costs["actor_samples"]) == current, "Actor replayed at handoff")
    cold = proof[0]["costs"]
    require(all(int(costs[k])*cold["actor_samples"] == cold[k]*current for k in ("palette_bytes", "morph_bytes"))
            and int(costs["uniform_bytes"]) == cold["uniform_bytes"] and
            not int(costs["solver_ticks"]) and not int(costs["runtime_ticks"]), "Different pose traffic")
    if build == "reference" and "cast_replacements" not in costs:
        require(all(int(costs[k]) == proof[0]["costs"][k] for k in ("geometry_bytes", "map_bytes")),
                "Reference did not rebuild the original mesh")
    else:
        require(int(costs["geometry_bytes"]) == proof[0]["batches"] and int(costs["map_bytes"]) == 0,
                "Unexpected compact asset transfer")
    phases = {}
    for label, index, next_size in (("grow", 1, 16), ("shrink", 3, 2)):
        start = events[index]["frame"]
        end = len(rows) if index == 3 else events[2]["frame"]
        require(end-start >= WINDOW, "Too few matching frames between saves")
        sample = rows[start:start+WINDOW]
        require(all(int(row["draws"]) == next_size for row in sample), label)
        # The first frame installs a new graph. The next one populates its
        # second slot. Keep steady samples separate from both cold frames.
        work = [{k:int(v) for k,v in row.items() if k not in CLOCKS and k != "frame"} for row in sample]
        require(all(x == work[2] for x in work[3:]), "Unexpected changes in steady work")
        phases[label] = dict(install=float(sample[0][CLOCKS[0]]),
                             second=float(sample[1][CLOCKS[0]]),
                             record=median(float(r[CLOCKS[0]]) for r in sample[2:]),
                             gpu=median(float(r[CLOCKS[2]]) for r in sample[2:]),
                             work=work[:3])
    workload(rows, {k:v["work"] for k,v in phases.items()}, events)
    return dict(name=name, build=build, device=device, phases=phases, events=events, costs=costs,
                log=digest(root/(name+".log")), csv=digest(root/(name+".csv")))


def exact(experiment):
    return dict(device=experiment["device"], work={p:v["work"] for p,v in experiment["phases"].items()})


def prepare(args):
    root = args.out
    root.mkdir(parents=True)
    for build in BUILDS:
        origin, target = getattr(args, build), player(root, build).player
        target.parent.mkdir()
        shutil.copyfile(origin, target)
        for item in origin.parent.glob("*.dll"):
            shutil.copyfile(item, target.parent/item.name)
    for filename in ("studio.glb", "studio.face.json"):
        shutil.copyfile(engine/"assets/characters"/filename, root/filename)
    layouts = [bake(args, root, n) for n in SIZE]
    fixed = identity(root)
    proof, pilot = None, None
    for build in BUILDS:
        launch = player(root, build)
        actual = normalized([render(launch, root, layout, f"proof-{build}-{n}", 1.25)
                             for n,layout in zip(SIZE, layouts, strict=True)])
        require(proof is None or actual == proof, "Stereo, pose or traffic mismatch")
        proof = actual
        name = "pilot-"+build
        switching(launch, root, *proof, name=name, validate=False)
        sample = exact(evidence(root, build, name, proof))
        require(pilot is None or sample == pilot, "Pilot GPU work mismatch")
        pilot = sample
    require(identity(root) == fixed, "Changed inputs during validation")
    save(root/"frozen.json", dict(identity=fixed, proof=proof, expected=pilot))
    print("Two cast sizes, identical stereo images and poses, same driver and window work")


def check(root):
    frozen = json.loads((root/"frozen.json").read_bytes())
    require(identity(root) == frozen["identity"], "Frozen experiment changed")
    for build in BUILDS:
        for n,expected in zip(SIZE, frozen["proof"], strict=True):
            require(snapshot(root/f"proof-{build}-{n}") == expected["outputs"], "Output proof changed")
        pilot = evidence(root, build, "pilot-"+build, frozen["proof"])
        require(exact(pilot) == frozen["expected"], "Original pilot no longer matches")
    return frozen


def schedule():
    for i, order in enumerate(ORDER):
        for j, arm in enumerate(order):
            build = "candidate" if arm == "B" else "reference"
            yield i, 2 if arm == "B" else (0 if j == BASE[i] else 1), build, f"run-{i}-{j}-{build}"


def paired(data):
    diffs = [b-a for a,_,b in data]
    # Host retirement can be immediate. Do not drop zero-valued trials
    # or invent percentage changes when a denominator is zero.
    relative = all(a > 0 for a,_,_ in data)
    return dict(reference=median(a for a,_,_ in data),
                candidate=median(b for _,_,b in data),
                aa_pct=median(100*(aa/a-1) for a,aa,_ in data) if relative else None,
                ab_pct=median(100*(b/a-1) for a,_,b in data) if relative else None,
                delta_ms=median(diffs), lower=sum(x < 0 for x in diffs))


def results(root):
    frozen = check(root)
    retained = {build: "cast_replacements" in evidence(
        root, build, "pilot-"+build, frozen["proof"])["costs"] for build in BUILDS}
    triples = [[None]*3 for _ in ORDER]
    runs = []
    for i, role, build, name in schedule():
        sample = evidence(root, build, name, frozen["proof"])
        require(exact(sample) == frozen["expected"], "Changed device or workload "+name)
        require(("cast_replacements" in sample["costs"]) == retained[build], "Changed transfer policy "+name)
        triples[i][role] = sample["phases"]
        runs.append(sample)
    summary = {}
    for phase in ("grow", "shrink"):
        summary[phase] = {}
        for field in ("install", "second", "record", "gpu"):
            data = [[r[phase][field] for r in group] for group in triples]
            summary[phase][field] = paired(data)
    return dict(frozen=frozen, runs=runs, summary=summary)


def steady_costs(sample):
    record = [float(r[CLOCKS[0]]) for r in sample]
    wait = [float(r[CLOCKS[1]]) for r in sample]
    gpu = [float(r[CLOCKS[2]]) for r in sample]
    combined = [t+w for t,w in zip(record, wait, strict=True)]
    fields = (("record", record), ("gpu", gpu), ("wait", wait), ("record_wait", combined))
    return {f"{key}_{metric}": value for key, series in fields for metric, value in stats(series).items()}


def windows(root, report):
    # Keep per-slot regressions visible in the original summary. Also show
    # the joint cost of filling both slots and the complete matched window.
    # Wait is charged to the receipt whose retirement was observed. These
    # sums are work counters, not wall time across overlapping GPU commands.
    data, steady = {}, {}
    # Include every shared post-installation frame up to the next save
    # outcome. All roles use the shortest available interval, with the
    # first two slots excluded. Startup precedes any successful transfer.
    events = [[e["frame"] for e in row["events"]] for row in report["runs"]]
    common = dict(startup=max(0, min(e[0]-2 for e in events)), grow=min(e[2]-e[1]-2 for e in events),
                  shrink=min(7200-e[3]-2 for e in events))
    for (i, role, _, name),run in zip(schedule(), report["runs"], strict=True):
        require(run["name"] == name, "Out of order trial")
        rows = list(csv.DictReader((root/(name+".csv")).read_text(encoding="utf8").splitlines()))
        for phase, base in (("startup", 0), ("grow", run["events"][1]["frame"]),
                            ("shrink", run["events"][3]["frame"])):
            count = common[phase]
            if count <= 0:
                continue
            sample = rows[base+2:base+2+count]
            require(len(sample) == count, "Truncated shared window")
            for key, value in steady_costs(sample).items():
                steady.setdefault(f"{phase}_{key}", [[None]*3 for _ in ORDER])[i][role] = value
        for phase, edit in (("grow", 1), ("shrink", 3)):
            start = run["events"][edit]["frame"]
            for label, length in (("slots", 2), ("window", WINDOW)):
                sample = rows[start:start+length]
                record = sum(float(row[CLOCKS[0]]) for row in sample)
                wait = sum(float(row[CLOCKS[1]]) for row in sample)
                for clock, value in (("record", record), ("wait", wait), ("record_wait", record+wait)):
                    key = f"{phase}_{label}_{clock}"
                    data.setdefault(key, [[None]*3 for _ in ORDER])[i][role] = value
    work = {k: v[2] for k,v in report["frozen"]["expected"]["work"].items()}
    return ({name: paired(samples) for name, samples in data.items()},
            dict(frames=common, work=work, costs={name: paired(samples) for name, samples in steady.items()}))


def controls(root, report):
    # Alter disposable copies, never the preserved trial. Recheck a positive
    # sample first so that a broken setup cannot pass every negative case.
    run = next(r for r in report["runs"] if r["build"] == "candidate")
    name, proof = run["name"], report["frozen"]["proof"]
    log = (root/(name+".log")).read_bytes()
    metrics = (root/(name+".csv")).read_bytes()
    with TemporaryDirectory(dir=root.parent) as directory:
        copy = Path(directory)
        shutil.copytree(root/name, copy/name)
        edits = {"invalid_time": ("gpu_ms", "inf"), "extra_submit": ("submissions", "2"),
                 "cache_miss": ("pipeline_hits", "0"), "out_of_window": ("copy_bytes", "4")}
        for defect in ("intact", "missed_event", "actor_replay", *edits, "stale_pose"):
            raw = log
            if defect == "missed_event":
                raw = raw.replace(b"renderer_watch rejected=3", b"missing", 1)
            if defect == "actor_replay":
                raw = raw.replace(b"cast_samples=7200", b"cast_samples=7201", 1)
            (copy/(name+".log")).write_bytes(raw)
            csvfile = copy/(name+".csv")
            if defect in edits:
                rows = list(csv.DictReader(metrics.decode().splitlines()))
                column, value = edits[defect]
                index = -1 if defect == "out_of_window" else run["events"][1]["frame"]
                rows[index][column] = value
                with csvfile.open("w", newline="") as output:
                    writer = csv.DictWriter(output, fieldnames=list(rows[0]))
                    writer.writeheader()
                    writer.writerows(rows)
            else:
                csvfile.write_bytes(metrics)
            if defect == "stale_pose":
                (copy/name/"pose0.bin").write_bytes(b"invalid")
            try:
                evidence(copy, "candidate", name, proof)
            except (ValueError, AssertionError):
                if defect == "intact":
                    raise
            else:
                require(defect == "intact", "Accepted "+defect)
            print(defect, "accepted" if defect == "intact" else "rejected")


def main():
    require(__debug__, "Use a Python interpreter with checks enabled")
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    for action in ("prepare", "run", "verify"):
        cmd = commands.add_parser(action)
        cmd.add_argument("--out", required=True, type=Path)
        if action == "prepare":
            for key in (*BUILDS, "inspect"):
                cmd.add_argument("--"+key, required=True, type=Path)
            cmd.add_argument("--node", default="node")
    args = parser.parse_args()
    root = args.out = args.out.resolve()
    if args.action == "prepare":
        prepare(args)
        return
    report = root/"report.json"
    if args.action == "run":
        frozen = check(root)
        require(not report.exists() and not list(root.glob("run-*.csv")), "Series already started")
        for _, _, build, name in schedule():
            switching(player(root, build), root, *frozen["proof"], name=name, validate=False)
            print(name, flush=True)
        save(report, results(root))
    preserved = json.loads(report.read_bytes())
    require(preserved == results(root), "Mismatched preserved summary")
    print(json.dumps(preserved["summary"]))
    cold, stable = windows(root, preserved)
    print(json.dumps(cold))
    print(json.dumps(stable))
    if args.action == "verify":
        controls(root, preserved)


if __name__ == "__main__":
    main()
