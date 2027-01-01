"""Re-use one frozen input experiment to compare two player builds without changing their graph or stimuli."""
import argparse
import json
from pathlib import Path
import shutil
from types import SimpleNamespace

from player_cost import BASE, ORDER, digest, identity, normalized, read, require, run, save, snapshot, summarize


def executable(folder, build):
    return SimpleNamespace(out=folder, player=folder/build/"studio.exe")


def identity_pair(folder):
    previous = json.loads((folder/"previous.json").read_bytes())
    results = {}
    for build in ("reference", "candidate"):
        actual = normalized(identity(executable(folder, build)))
        files = actual["hashes"].copy()
        original = previous["inputs"]["hashes"].copy()
        exe = files.pop("studio.exe")
        if build == "reference":
            require(exe == original["studio.exe"], "Reference player changed")
        original.pop("studio.exe")
        for name in list(original):
            if name.endswith(".dll"):
                original.pop(name)
                files.pop(name)
        require(files == original, "Graph, stimuli, runtime, assets or shaders changed")
        results[build] = actual
    a, b = [v["hashes"].copy() for v in results.values()]
    require(a.pop("studio.exe") != b.pop("studio.exe") and a == b, "Expected distinct players and identical packages")
    return {"previous": previous, "builds": results}


def preflight(args):
    source, folder = args.series.resolve(), args.out
    prior = json.loads((source/"frozen.json").read_bytes())
    require(normalized(identity(SimpleNamespace(out=source, player=args.reference))) == prior["inputs"],
            "Expected original player and libraries for the frozen run")
    folder.mkdir(parents=True)
    save(folder/"previous.json", prior)
    # Both launches receive the exact same module files. These two stimuli
    # contain no solver. The old DLL hashes stay in the original series.
    for name, old in prior["inputs"]["hashes"].items():
        if name == "studio.exe" or name.endswith(".dll"):
            continue
        rel = Path(".studio/renderer")/name if name.endswith(".spv") else Path(name)
        require(digest(source/rel) == old, "Source digest mismatch "+name)
        (folder/rel).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source/rel, folder/rel)
    for key, exe in (("reference", args.reference), ("candidate", args.player)):
        dest = executable(folder, key).player
        dest.parent.mkdir()
        shutil.copyfile(exe, dest)
        for dll in args.player.parent.glob("*.dll"):
            shutil.copyfile(dll, dest.parent/dll.name)
    frozen = identity_pair(folder)
    expected = {}
    for arm in "AB":
        for build in ("reference", "candidate"):
            cfg = executable(folder, build)
            proof = run(cfg, f"proof-{build}-{arm}", arm, True)
            require(proof == prior["proof"], "New run disagrees with the original diagnostic outputs")
            pilot = run(cfg, f"pilot-{build}-{arm}", arm)
            require(pilot["device"] == prior["device"] and pilot["work"] == prior["work"], "Pilot drift")
            require(pilot["inputs"] == expected.setdefault(arm, pilot["inputs"]), "Producer budget changed")
    require(identity_pair(folder) == frozen, "Input changed during validation")
    save(folder/"frozen.json", dict(identity=frozen, expected=expected))
    print("Frozen old player, new player, shared libraries, identical results, producer budgets and GPU work")


def schedule():
    for i, order in enumerate(ORDER):
        for arm in ("AB" if i % 2 == 0 else "BA"):
            for j, version in enumerate(order):
                build = "reference" if version == "A" else "candidate"
                role = 2 if version == "B" else (0 if BASE[i] == j else 1)
                yield i, arm, role, build, f"{i}-{arm}-{j}-{build}"


def check(folder):
    frozen = json.loads((folder/"frozen.json").read_bytes())
    require(identity_pair(folder) == frozen["identity"], "Changed comparison inputs")
    source = frozen["identity"]["previous"]
    for arm in "AB":
        for build in ("reference", "candidate"):
            require(snapshot(folder/f"proof-{build}-{arm}") == source["proof"], "Output proof changed")
    return frozen


def result(folder):
    frozen = check(folder)
    old = frozen["identity"]["previous"]
    rows = {arm: [[None]*3 for _ in ORDER] for arm in "AB"}
    runs = []
    for i, arm, role, build, name in schedule():
        unit = read(folder, name, arm)
        require(unit["inputs"] == frozen["expected"][arm], "Changed input counters")
        require(unit["device"] == old["device"] and unit["work"] == old["work"], "Changed device or GPU workload")
        rows[arm][i][role] = unit
        runs.append(dict(name=name, build=build, **unit))
    return dict(frozen=frozen, runs=runs, summary={arm: summarize(series) for arm, series in rows.items()})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    prepare = commands.add_parser("prepare")
    for name in ("series", "reference", "player"):
        prepare.add_argument("--"+name, type=Path, required=True)
    for command in (prepare, commands.add_parser("run"), commands.add_parser("verify")):
        command.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    folder = args.out = args.out.resolve()
    if args.action == "prepare":
        preflight(args)
        return
    if args.action == "run":
        check(folder)
        for _, arm, _, build, name in schedule():
            run(executable(folder, build), name, arm)
        data = result(folder)
        save(folder/"report.json", data)
        for arm, series in data["summary"].items():
            for name, row in series.items():
                print(arm, name, "medians", row["median"], "paired deltas", row["paired_median"])
    require(json.loads((folder/"report.json").read_bytes()) == normalized(result(folder)), "Comparison report mismatch")
    print("Verified 24 processes and 6144 steady frames for the two input paths")


if __name__ == "__main__":
    main()
