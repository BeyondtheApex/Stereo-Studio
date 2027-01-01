"""Replay an entire cold-start witness before comparing the first handoff."""
import argparse
import hashlib
import json
from itertools import permutations
import shutil
from pathlib import Path
from statistics import median

from check import FirstFrames, invoke, record, require, startup, witness


def digest(file):
    return hashlib.sha256(file.read_bytes()).hexdigest()


def inspect(folder):
    report = json.loads((folder / "startup.json").read_bytes())
    prepared = folder / "prepared"
    manifest = prepared / "launch.json"
    request = json.loads(manifest.read_bytes())
    if (folder / "studio_host.exe").exists():
        require(digest(folder / "studio_host.exe") == report["host"], "Changed host binary")
    require(set(request) == {"contracts", "project", "program", "options", "modules"}, "Extra launch inputs")
    require(report["launch"] == digest(manifest) and
            request["program"]["sha256"] == digest(prepared / "program.ir.json"), "Changed launch or program")
    require([Path(item["file"]).name for item in request["modules"]] == ["coordinates.dll", "observer.dll"],
            "Expected the two-module project")
    for item in request["modules"]:
        require(digest(Path(request["project"]) / item["file"]) == item["sha256"], "Changed module")
    require(len(report["runs"]) >= 6, "Expected at least six measured starts")
    hardware = None
    for number, expected in enumerate([report["warmup"], *report["runs"]], -1):
        run = folder / f"run-{number}"
        output = (run / "output.log").read_text(encoding="utf8")
        actual = record(output, "launch_host")
        require(digest(run / "launch.json") == digest(manifest) and
                digest(run / "program.ir.json") == request["program"]["sha256"] and
                all(actual[k] == v for k, v in request.items()), "Changed inputs")
        for text in ("native systems=3 input=22 changed=0 rejected=0 disabled=0 failed=0",
                     "Vulkan errors=0 warnings=0", "rendered=11 presented=11", "dropped_events=0",
                     "raster_samples=1 ", "extent=768x432x2 shadow=256 rate=120",
                     "physicsHz=120 physicsHz_source=cli", "displayHz=90 displayHz_source=project",
                     "startSeconds=0.125 startSeconds_source=program", "physics=direct frames=11"):
            require(text in output, f"Wrong startup workload in {run}: {text}")
        require(startup(output, (768, 432)) == expected and
                witness(run, {"roles": 1}, 11, "768x432") == report["witness"], f"Changed evidence in {run}")
        current = {k: v for k, v in expected.items() if not k.endswith("_ms")}
        if hardware is None:
            hardware = current
        require(hardware == current, "Different hardware settings")
    medians = {k: median(r[k] for r in report["runs"]) for k in report["warmup"] if k.endswith("_ms")}
    require(report["medians"] == medians, "Wrong startup medians")
    # The project is recompiled for the new host. Compare configuration and
    # authored data independently from absolute paths and binary identities.
    result = dict(options=request["options"], hardware=hardware, witness=report["witness"],
                  program=json.loads((prepared / "program.ir.json").read_bytes()), rounds=len(report["runs"]))
    return result, medians


def compare(control, candidate):
    a, first = inspect(control)
    b, second = inspect(candidate)
    for field in a:
        require(a[field] == b[field], "Changed startup " + field)
    print("PASS two native modules, full workload and all stereo samples across", a["rounds"], "starts")
    for key, value in first.items():
        print(key, round(value, 4), round(second[key], 4), "delta", round(second[key] - value, 4))


def measure(args):
    names = ["control", "candidate"] + (["historical"] if args.historical else [])
    sources = [args.control, args.candidate]
    hosts = list(args.hosts)
    if args.historical:
        sources.append(args.historical[0])
        hosts.append(args.historical[1])
    orders = list(permutations(names))
    require(args.rounds >= 6 and not args.rounds % len(orders), "Complete at least six balanced rounds")
    sequence = [names, *(orders * (args.rounds // len(orders)))]
    root = args.out.resolve()
    root.mkdir(parents=True)
    samples, projects = {}, []
    for name, source, host in zip(names, sources, hosts):
        target = root / name
        shutil.copytree(source / "prepared", target / "prepared")
        request = target / "prepared" / "launch.json"
        host = host.resolve()
        invoke(host, "--check", request, cwd=root)
        projects.append(json.loads(request.read_bytes()))
        samples[name] = FirstFrames(target, host)
    for key in ("options", "program", "modules"):
        require(projects[0][key] == projects[1][key], "Different paired inputs " + key)
    for order in sequence:
        for name in order:
            samples[name].start()
    for name in names:
        samples[name].write()
        shutil.copyfile(samples[name].host, root / name / "studio_host.exe")
    (root / "orders.json").write_text(json.dumps(dict(prime=names, rounds=sequence[1:]), indent=2))
    compare(root / "control", root / "candidate")
    if args.historical:
        print("Contemporaneous historical build and candidate")
        compare(root / "historical", root / "candidate")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("control", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("--hosts", nargs=2, type=Path, metavar=("CONTROL", "CANDIDATE"))
    parser.add_argument("--historical", nargs=2, type=Path, metavar=("ARCHIVE", "HOST"))
    parser.add_argument("--out", type=Path)
    parser.add_argument("--rounds", type=int, default=6)
    args = parser.parse_args()
    if args.hosts and args.out:
        measure(args)
    elif args.hosts or args.out or args.historical:
        parser.error("Measuring requires --hosts CONTROL CANDIDATE and --out NEW_DIRECTORY")
    else:
        compare(args.control, args.candidate)
