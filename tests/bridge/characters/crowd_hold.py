"""Re-run the two retained-cast players with no edits during a long 16-actor interval."""
import argparse
import json
from pathlib import Path
import shutil

from crowd import trial, verify_switch
from crowd_cost import (BUILDS, ORDER, digest, identity, paired, player, records, require, results,
                        schedule, steady_costs, workload)
from player import save

FRAMES, WARM, STEADY = 5376, 128, 2048


def sample(root, frozen, build, name):
    device, events, costs, rows = records(root, name, FRAMES, hold=True)
    require(device == frozen["expected"]["device"], "Changed GPU")
    workload(rows, frozen["expected"]["work"], events)
    verify_switch(root/name, *frozen["proof"], events, costs, rows, True, hold=True)
    current = FRAMES-events[1]["frame"]
    require(current >= WARM+STEADY, "Too few frames after installation")
    large = frozen["proof"][1]
    cold = large["costs"]
    require(all(int(costs[k])*cold["actor_samples"] == cold[k]*current for k in ("palette_bytes", "morph_bytes"))
            and int(costs["geometry_bytes"]) == large["batches"] and not int(costs["map_bytes"]) and
            int(costs["uniform_bytes"]) == cold["uniform_bytes"] and
            not int(costs["solver_ticks"]) and not int(costs["runtime_ticks"]), "Changed source traffic")
    return dict(name=name, build=build, events=events, costs=costs, steady=steady_costs(rows[-STEADY:]),
                log=digest(root/(name+".log")), csv=digest(root/(name+".csv")))


def prepare(root, source):
    # Retain exactly the executables, libraries and graph snapshot of a
    # complete prior comparison. A fresh folder keeps that evidence intact.
    report = json.loads((source/"report.json").read_bytes())
    require(report == results(source), "Prior comparison failed verification")
    require(all("cast_replacements" in trial["costs"] for trial in report["runs"]),
            "Both builds must reuse the same cast resources")
    root.mkdir(parents=True)
    frozen = report["frozen"]
    for name in frozen["identity"]["files"]:
        target = root/name
        target.parent.mkdir(exist_ok=True, parents=True)
        shutil.copyfile(source/name, target)
    frozen["interval"] = dict(frames=FRAMES, warm=WARM, steady=STEADY)
    frozen["source"] = digest(source/"report.json")
    require(identity(root) == frozen["identity"], "Copy mismatch")
    frozen["pilot"] = {}
    for build in BUILDS:
        name = "pilot-"+build
        trial(player(root, build), root, name, FRAMES, False, hold=True)
        frozen["pilot"][build] = sample(root, frozen, build, name)
        print(name, frozen["pilot"][build]["events"])
    require(identity(root) == frozen["identity"], "Pilot changed the inputs")
    save(root/"frozen.json", frozen)


def check(root):
    frozen = json.loads((root/"frozen.json").read_bytes())
    require(identity(root) == frozen["identity"] and
            frozen["interval"] == dict(frames=FRAMES, warm=WARM, steady=STEADY), "Changed inputs or interval")
    for build in BUILDS:
        require(sample(root, frozen, build, "pilot-"+build) == frozen["pilot"][build], "Pilot changed")
    return frozen


def report(root):
    frozen = check(root)
    runs = []
    groups = {}
    for i, role, build, name in schedule():
        row = sample(root, frozen, build, name)
        runs.append(row)
        for field, value in row["steady"].items():
            groups.setdefault(field, [[None]*3 for _ in ORDER])[i][role] = value
    return dict(frozen=frozen, runs=runs, paired={k:paired(v) for k,v in groups.items()})


def main():
    require(__debug__, "Use a Python interpreter with checks enabled")
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    for action in ("prepare", "run", "verify"):
        cmd = commands.add_parser(action)
        cmd.add_argument("--out", type=Path, required=True)
        if action == "prepare":
            cmd.add_argument("--verified", type=Path, required=True)
    args = parser.parse_args()
    root = args.out.resolve()
    if args.action == "prepare":
        prepare(root, args.verified.resolve())
        return
    path = root/"report.json"
    if args.action == "run":
        check(root)
        require(not path.exists() and not list(root.glob("run-*.csv")), "Series already started")
        for _, _, build, name in schedule():
            trial(player(root, build), root, name, FRAMES, False, hold=True)
            print(name, flush=True)
        save(path, report(root))
    saved = json.loads(path.read_bytes())
    require(saved == report(root), "Changed measurements")
    print(json.dumps(saved["paired"]))


if __name__ == "__main__":
    main()
