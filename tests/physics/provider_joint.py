"""Recreate the full 65-body retarget workload and verify the frame-50 Vulkan API trace.

The API layer changes timings. Keep these processes separate from storage_cost.py's
interleaved runs. The historical program is read as data and never executed.
"""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import shutil

from storage_cost import COUNTERS, N, COLD, binary, content, profile, read, run
from retarget import compile_ir
from retarget_cost import digest, project, require


def load(path):
    return json.loads(path.read_bytes())


def save(path, data):
    with path.open("x", encoding="utf8") as stream:
        json.dump(data, stream, ensure_ascii=False, indent=2, allow_nan=False)
        stream.write("\n")


def identity(obj):
    data = json.dumps(obj, separators=(",", ":"), ensure_ascii=False, sort_keys=True, allow_nan=False)
    return hashlib.sha256(data.encode("utf8")).hexdigest()


def tree(folder):
    return {p.relative_to(folder).as_posix(): digest(p) for p in folder.rglob("*") if p.is_file()}


def scene(folder, archived=False):
    """Compare authored data separately from regenerated shader and module binaries."""
    document = load(folder / "track.ir.json")
    code = {"surface": document["shading"].pop("module")}
    bindings = []
    for step in document["compute"]["steps"]:
        if step["op"] != "kernel":
            continue
        code[step["name"]] = step.pop("module")
        for port in step["ports"]:
            # Only the archived fixture contains the removed private wire type.
            if archived and "physics" in port:
                old = port.pop("physics")
                require(old["channel"] == "rigid" and old["sample"] in ("current", "presented"),
                        "Unexpected historical input")
                suffix = ".presented" if old["sample"] == "presented" else ""
                port["publication"] = dict(source="physics.rigid"+suffix, format="pose.transform.v1", stride=28)
            if source := port.get("publication"):
                if source["source"].startswith("physics."):
                    require(source["format"] == "pose.transform.v1" and source["stride"] == 28, "Bad pose stride")
                    bindings.append([step["name"], port["name"], source["source"]])
    require(bindings == [["prepare", "points", "physics.rigid.presented"],
                         ["prepare", "current", "physics.rigid"],
                         ["generate", "points", "physics.rigid.presented"]], "Wrong rigid publication")
    require(len(document["world"]["instances"]) == 65 and
            any(b["name"] == "vertices" and b["capacity"] == 195 for b in document["compute"]["buffers"]),
            "Expected 65 dynamic bodies and 65 output triangles")
    if not archived:
        settings = load(folder / "track.json")
        require(settings["rows"] == settings["capacity"] == 65 and settings["mode"] == "track" and
                settings["sample"] == "presented", "Wrong joint world")
    launch = load(folder / "track/launch.json")
    require(launch["program"]["sha256"] == digest(folder / "track.ir.json") and
            launch["modules"] == [dict(file="joints.dll", sha256=digest(folder / "joints.dll"))],
            "Inconsistent module or program")
    return dict(data=identity(document), shaderCode=code, options=launch["options"], workload=identity(document["world"]),
                module=digest(folder / "joints.dll"), contracts=launch["contracts"])


def capture_baseline(folder):
    if (folder / "evidence.json").is_file():
        check(folder)
        return load(folder / "evidence.json")["candidate"]
    trace = folder / "after-trace"
    audit = folder / "after-audit"
    workload = Path(load(trace / "launch.json")["project"])
    spec = load(folder / "subject.json")
    require(spec["workload"]["world"] and spec["workload"]["frames"] == N and
            spec["workload"]["warmup"] == COLD, "Expected the full allocator comparison")
    for name, value in spec["workload"]["assets"].items():
        require(digest(workload / name) == value, f"Historical workload drift: {name}")
    return observe(trace, audit, scene(workload, archived=True))


def observe(trace, audit, workload):
    seq, _, rows, _ = read(trace)
    images = {p.name: digest(p) for p in (audit / "layers").glob("*.png")}
    require(len(images) == 2*((N-1)//90+1), "Missing stereo captures")
    with (trace / "allocations.csv").open(encoding="utf-8-sig", newline="") as f:
        events = [{k: int(v) for k, v in row.items()} for row in csv.DictReader(f)]
    require([row["tick"] for row in events] == list(range(1, N)), "Missing closed display intervals")
    target = events[49]
    frame = {k: rows[50][k] for k in COUNTERS}
    require(frame["tick"] == frame["px_tick"] == "66" and target["tick"] == 50 and
            target["binds"] == 13 and not any(target[k] for k in ("allocations", "frees", "pipelines")),
            f"Frame 50 changed: {target}, {frame}")
    keys = ("binds", "allocations", "frees", "pipelines")
    return dict(scene=workload, counters=identity(seq), frames=len(seq), eyes=images, frame50=frame,
                interval50={k: target[k] for k in keys},
                totals={k: sum(row[k] for row in events) for k in keys})


def compare(baseline, candidate):
    for key in ("data", "options", "workload"):
        require(baseline["scene"][key] == candidate["scene"][key], f"Authored input changed: {key}")
    for key in ("frames", "counters", "frame50", "eyes", "interval50"):
        require(baseline[key] == candidate[key], f"Joint world changed: {key}")
    for key in ("binds", "allocations", "frees", "pipelines"):
        require(candidate["totals"][key] <= baseline["totals"][key],
                f"Additional API work: {key} {candidate['totals']}")


def check(folder):
    evidence = load(folder / "evidence.json")
    require(tree(folder / "project") == evidence["project"] and tree(folder / "audit") == evidence["audit"] and
            tree(folder / "trace") == evidence["trace"], "Modified audit or API trace")
    profile(folder / "trace", verify=True)
    current = observe(folder / "trace", folder / "audit", scene(folder / "project"))
    require(current == evidence["candidate"], "Modified summary")
    compare(evidence["reference"], current)
    print("Joint world", current["frames"], "frames", len(current["eyes"]), "eyes", current["counters"])
    print("frame 50, physics tick 66", current["interval50"], "all closed intervals", current["totals"])


def capture(folder, build, history, node):
    args = argparse.Namespace(host=build / "bin/studio_host.exe", check=build / "bin/studio_retarget.exe",
                              module=build / "native/studio_tracker_host.dll", node=node, world=True)
    reference = capture_baseline(history)
    folder.mkdir(parents=True, exist_ok=False)
    work = folder / "project"
    work.mkdir()
    shutil.copy2(args.module, work / "joints.dll")
    compile_ir(args, work, "track")
    project(args, work, "track")
    def fingerprint():
        return dict(programs=binary(args.host), resources=content(args.host), checker=digest(args.check),
                    project=tree(work))
    pinned = fingerprint()
    audit = run(folder, work, args.host, "audit", audit=True)
    trace = run(folder, work, args.host, "trace", trace=True)
    require(pinned == fingerprint(), "Program, modules or resources changed during capture")
    profile(trace)
    candidate = observe(trace, audit, scene(work))
    save(folder / "evidence.json", dict(**pinned, reference=reference, candidate=candidate,
                                      archive=str(history), audit=tree(audit), trace=tree(trace)))
    check(folder)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--build", type=Path)
    parser.add_argument("--reference", type=Path, help="alloc16-perf01 or a previously verified evidence directory")
    parser.add_argument("--verify", action="store_true")
    parser.add_argument("--node", default=shutil.which("node"))
    opts = parser.parse_args()
    if opts.verify:
        check(opts.output.resolve())
    elif opts.build and opts.reference and opts.node:
        capture(opts.output.resolve(), opts.build.resolve(), opts.reference.resolve(), opts.node)
    else:
        parser.error("Use --verify or supply --build and --reference")
