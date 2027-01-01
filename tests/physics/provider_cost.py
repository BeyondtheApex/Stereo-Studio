"""Separate, installed comparisons for the optional solver boundary.

The executable-only trend protocol deliberately rejects altered DLL sets.
Here the only allowed library differences are the provider itself, or its
four pinned dependencies when comparing a disabled system with its omission.
Use prepare for sync validation and pixel evidence, time on a quiet machine,
then verify for an independent replay of the archived counters.
"""
import argparse
import csv
import json
import os
from pathlib import Path
import re
import statistics
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "tools/performance"), str(ROOT / "tools")]
import measure
import trends
import bundle
import workloads as loads
from performance import players
from workloads import require

COMPARISONS = {
    "port": ("reference", "builtin", ["rigid", "mixed"]),
    "module": ("builtin", "module", ["rigid", "mixed"]),
    "excluded": ("module", "none", ["cast"]),
    "inactive": ("builtin", "module", ["cast"]),
}
# Preserve the original five workload pairs for existing capture directories.
DEFAULT_PAIRS = ["port", "module", "excluded"]
SDK = set(players.PHYSX)


def save(path, data):
    with path.open("x", encoding="utf-8") as stream:
        json.dump(data, stream, ensure_ascii=False, allow_nan=False, indent=2)
        stream.write("\n")


def libraries(files):
    return {k: v for k, v in files.items() if k != "studio.exe"}


def check_pair(pair, data):
    before, after, cases = COMPARISONS[pair]
    a, b, c = [data["players"][tag] for tag in "ABC"]
    require(a == b and a["studio.exe"] != c["studio.exe"], "Incorrect control programs")
    require(data["modes"] == [before, after] and data["args"]["cases"] == cases, "Different workload pair")
    for files, mode in ((a, before), (c, after)):
        require((bundle.SOLVER in files) == (mode == "module"), "Wrong provider payload")
        require(SDK.intersection(files) == (set() if mode == "none" else SDK), "Wrong SDK payload")
    varying = {bundle.SOLVER}
    if pair == "excluded":
        varying.update(SDK)
    stable = lambda table: {k: v for k, v in libraries(table).items() if k not in varying}
    require(stable(a) == stable(c) and "SDL3.dll" in a, "SDK, graphics shader or dependency changed")


def check_installation(path, data, plan):
    require(data["workload"] == loads.identity(plan), "Wrong workload revision")
    check_pair(data["pair"], data)
    require(data["settings"] == plan["settings"], "Changed sampling settings")
    for case in data["args"]["cases"]:
        require(data["caseSources"][case] == plan["inputs"][plan["cases"][case]["path"]], "Wrong program")
    players.installed(path, data)
    for name, digest in plan["inputs"].items():
        require(loads.sha(path / name) == digest, f"Input changed: {name}")
    for tag, mode in zip("AC", data["modes"]):
        exe = players.launch_path(path, data, tag)
        imported = set(bundle.imports(exe))
        require(bool(imported.intersection(name.lower() for name in SDK)) ==
                (mode in ("reference", "builtin")), "Unexpected PE imports")
        if mode == "module":
            deps = set(bundle.imports(exe.parent / bundle.SOLVER))
            require("physx_64.dll" in deps, "Provider does not contain the solver")


def prepare(path, pair, args, plan):
    before, after, cases = COMPARISONS[pair]
    path.mkdir(parents=True, exist_ok=False)
    bins = {tag: getattr(args, mode).resolve(strict=True) for tag, mode in zip("AC", (before, after))}
    programs = {tag: players.player(exe) for tag, exe in bins.items()}
    programs["B"] = programs["A"]
    data = dict(pair=pair, modes=[before, after], players=programs, deployment="installed",
                workload=loads.identity(plan), settings=plan["settings"], exclude_from_trends=True,
                caseSources={k: plan["inputs"][plan["cases"][k]["path"]] for k in cases},
                args=dict(cases=cases, reverse=args.reverse))
    check_pair(pair, data)
    for name, digest in plan["inputs"].items():
        players.copy_checked(args.frozen / name, path / name, digest)
    for tag, src in bins.items():
        folder = players.launch_path(path, data, tag).parent
        for name, digest in programs[tag].items():
            players.copy_checked(src.parent / name, folder / name, digest)
    check_installation(path, data, plan)
    evidence = {}
    for case in cases:
        cfg = plan["cases"][case]
        for tag in "AC":
            folder = path / f"stereo-{case}-{tag}"
            folder.mkdir()
            exe, _, _ = players.activate(path, data, case, tag, plan)
            command = players.proof_command(folder, plan["settings"], cfg)
            command[0] = str(exe)
            with (folder / "output.log").open("xb") as log:
                subprocess.run(command, cwd=path, env=dict(os.environ, VK_LAYER_VALIDATE_SYNC="1"),
                               stdout=log, stderr=subprocess.STDOUT, check=True, timeout=180)
            result = players.replay_stereo(folder, plan["settings"], cfg)
            require(result == evidence.setdefault(case, result), f"{pair}/{case}: different pixels, events or state")
            print(pair, case, tag, len(result["images"]), "verified stereo layers", flush=True)
    data["stereo"] = evidence
    save(path / "prepared.json", data)


def verify_stereo(path, data, plan):
    check_installation(path, data, plan)
    for case in data["args"]["cases"]:
        for tag in "AC":
            result = players.replay_stereo(path / f"stereo-{case}-{tag}", plan["settings"], plan["cases"][case])
            require(result == data["stereo"][case], "Archived stereo evidence changed")


def capture(path, data, plan, args):
    require(not (path / "timings.json").exists(), "Timing folder already used")
    cases = data["args"]["cases"]
    order = list(trends.schedule(cases, args.rounds, reverse=data["args"]["reverse"]))
    runs = dict(rounds=args.rounds, machine=measure.machine(args.cpu), prime=[], runs=[])
    for case in cases:
        for tag in "AC":
            runs["prime"].append(measure.run(path, data, case, tag, -1, plan, args.timeout))
    for case, tag, rep in order:
        run = measure.run(path, data, case, tag, rep, plan, args.timeout)
        folder = path / run["log"]
        run["evidence"] = {name: loads.sha(folder / name) for name in ("frame.csv", "output.log")}
        runs["runs"].append(run)
    save(path / "timings.json", runs)


def check_command(path, data, plan, run, prime):
    case, tag, rep = run["case"], run["version"], run["rep"]
    require((rep == -1) == prime, "Warm-up crossed the measured window")
    cfg, settings = plan["cases"][case], plan["settings"]
    folder = path / f"{case}-{tag}-{rep:02d}"
    argv = [str(players.launch_path(path, data, tag)), "--program", str(path / "active.ir.json"),
            "--headless", "--size", settings["size"], "--fps", str(settings["fps"]),
            "--rate", str(settings["rate"]), "--workers", "0", "--frames",
            str(24 if prime else cfg["frames"]), "--warmup", str(0 if prime else settings["warmup"]),
            "--prewarm", "--prewarm-frames", "--no-capture", *cfg["flags"],
            "--metrics", str(folder / "frame.csv")]
    require(run["command"] == argv and run["log"] == folder.name and
            run["source"] == data["caseSources"][case], "Changed command, player or program")
    require(run["elapsed"] > 0, "Missing process interval")
    if prime:
        log = (folder / "output.log").read_text(encoding="utf8", errors="replace")
        require("Vulkan errors=0 warnings=0" in log and "validation=0" in log, "Invalid warm-up")
    return folder


def check_solver(log, case, frames, settings):
    active = case != "cast"
    backend = "direct" if active else "inactive"
    started = re.findall(r"^start .*? physics=(\w+) frames=(\d+)$", log, re.MULTILINE)
    require(started == [(backend, str(frames))], f"Unexpected solver state or duration in {case}")
    prewarm = re.findall(r"^warmup_physics_steps=(\d+) ", log, re.MULTILINE)
    require(prewarm == {"rigid": ["2"], "mixed": ["14"], "cast": []}[case],
            f"Changed solver prewarm in {case}")
    counts = re.findall(r"^physics steps=(\d+) grabs=(\d+) releases=(\d+) touches=(\d+) missing=(\d+)"
                        r".*? errors=(\d+) warnings=(\d+) sdk_submits=(\d+) timed=(\d+) ", log, re.MULTILINE)
    steps = (frames-1)*settings["rate"]//settings["fps"] if active else 0
    # These fixed timing runs have SDK profiling disabled.
    # The pinned rigid and mixed programs grab and release the same object once.
    # Only the rigid run includes a separate touch. A disabled cast never steps.
    expected = (steps, int(active), int(active), int(case == "rigid"), 0, 0, 0, 0, 0)
    require(len(counts) == 1 and tuple(map(int, counts[0])) == expected,
            f"Changed solver load or contact diagnostics in {case}")


def analyze(path, data, plan):
    times = loads.read(path / "timings.json")
    cases = data["args"]["cases"]
    rounds = times["rounds"]
    order = list(trends.schedule(cases, rounds, reverse=data["args"]["reverse"]))
    require(order == [(r["case"], r["version"], r["rep"]) for r in times["runs"]], "Wrong pairing or order")
    require([(case, tag) for case in cases for tag in "AC"] ==
            [(r["case"], r["version"]) for r in times["prime"]], "Missing paired warm-up")
    for run in times["prime"]:
        check_command(path, data, plan, run, True)
    result = {}
    for case in cases:
        cfg, settings = plan["cases"][case], plan["settings"]
        warm = settings["warmup"]
        records = {k: {} for k in "ABC"}
        windows = {k: [] for k in records}
        states, hardware, scopes = set(), set(), set()
        for run in times["runs"]:
            if run["case"] != case:
                continue
            tag, rep = run["version"], run["rep"]
            folder = check_command(path, data, plan, run, False)
            require(all(loads.sha(folder / name) == run["evidence"][name] for name in ("frame.csv", "output.log")),
                    "Changed timing evidence")
            log = (folder / "output.log").read_text(encoding="utf-8", errors="replace")
            require("Vulkan errors=0 warnings=0" in log and "dropped_events=0" in log, "Validation or event failure")
            check_solver(log, case, cfg["frames"], settings)
            metrics, state = trends.summarize(folder / "frame.csv", settings, cfg["frames"], run["host"])
            metrics.update(trends.interval(log, warm, cfg["frames"] - warm, scopes))
            states.add(state)
            lines = [s for s in log.splitlines() if s.startswith(("device=", "raster_samples=", "avatar_vertices="))]
            require(run["hardware"] == lines and len(lines) == 3 and "validation=0" in lines[0] and
                    f"raster_samples={cfg['samples']} " in log and
                    f"extent={settings['size']}x2 shadow=2048 rate={settings['rate']}" in log,
                    "Different hardware or timing quality")
            hardware.add(tuple(lines))
            records[tag][rep] = metrics
            with (folder / "frame.csv").open(encoding="utf-8-sig", newline="") as stream:
                rows = list(csv.DictReader(stream))[warm:]
            frame = [float(row["frame_ms"]) for row in rows]
            startup = re.search(r"^program=.* load_ms=([.0-9]+)", log, re.MULTILINE)
            warmup = re.search(r"^warmup_physics_steps=(\d+) load_ms=([.0-9]+)", log, re.MULTILINE)
            windows[tag].append(dict(load_ms=float(startup[1]) if startup else None,
                                     prewarm_ms=float(warmup[2]) if warmup else None,
                                     frame_50_ms=frame[50-warm] if 0 <= 50-warm < len(frame) else None,
                                     headroom_miss=100 * sum(t > settings["budgetMs"] * .7 for t in frame) / len(frame),
                                     elapsed_ms=run["elapsed"] * 1000, worst_frame=warm + frame.index(max(frame))))
        require(len(states) == len(hardware) == 1 and scopes == {2}, "Different state, hardware or counter coverage")
        require(not trends.compare_interval(records), "Incomplete host interval comparison")
        a, b, c = ([records[tag][rep] for rep in range(rounds)] for tag in "ABC")
        points = [dict(binary=players.executable(data["players"][tag]), values=trends.aggregate(a, b, group))
                  for tag, group in (("A", a), ("C", c))]
        changes = {key: trends.changes(points, key) for key in points[1]["values"]}
        gates = [key for key, detail in changes.items() if trends.COLUMNS[key]["gate"] and
                 detail["flag"] in ("drift", "regression")]
        if points[1]["values"]["frame_p95"]["value"] > settings["budgetMs"] * .7:
            gates.append("30% headroom")
        result[case] = dict(points=points, changes=changes, blockers=gates, windows=windows,
                            state=states.pop(), hardware=hardware.pop())
        center = lambda group, key: round(statistics.median(row[key] for row in group), 4)
        print(data["pair"], case, {key: [center(group, key) for group in (a, b, c)]
              for key in ("frame_p95", "frame_p99", "frame_worst", "physics", "cpu", "gpu", "upload", "readback")},
              "blockers", gates, flush=True)
    return result


def verify_counterpart(root, pair, data, current, plan):
    path = root.resolve() / pair
    other = loads.read(path / "prepared.json")
    reverse = data["args"]["reverse"]
    require(type(reverse) is bool and {**data, "args": {**data["args"], "reverse": not reverse}} == other,
            "Expected identical installed programs and workloads with the opposite order")
    verify_stereo(path, other, plan)
    first = analyze(path, other, plan)
    require(loads.read(path / "summary.json") == json.loads(json.dumps(first)), "Counterpart summary mismatch")
    for case, report in current.items():
        previous = first[case]
        require(not previous["blockers"], f"Counterpart blocked on {case}: {previous['blockers']}")
        require(previous["hardware"] == report["hardware"] and previous["state"] == report["state"],
                f"Changed hardware or solver output in {case}")
        require(all(len(previous["windows"][tag]) == len(report["windows"][tag]) for tag in "ABC"),
                f"Changed paired process count in {case}")
        repeat = [key for key, value in report["changes"].items()
                  if value["flag"] == previous["changes"][key]["flag"] == "review"]
        print(pair, case, "reviewed in both orders", repeat)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("phase", choices=("prepare", "time", "verify"))
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--frozen", type=Path, required=True)
    parser.add_argument("--pairs", choices=list(COMPARISONS), nargs="+", default=DEFAULT_PAIRS)
    for key in ("reference", "builtin", "module", "none"):
        parser.add_argument("--" + key, type=Path)
    parser.add_argument("--rounds", type=int, default=4)
    parser.add_argument("--reverse", action="store_true")
    parser.add_argument("--counterpart", type=Path, help="Verify an opposite-order report against this run")
    parser.add_argument("--cpu", default="AMD Ryzen 7 9700X")
    parser.add_argument("--timeout", type=int, default=150)
    args = parser.parse_args()
    require(args.counterpart is None or args.phase == "verify", "--counterpart is for verification only")
    plan = loads.validate(args.frozen)
    require(len(set(args.pairs)) == len(args.pairs), "Duplicate pair")
    if args.phase == "prepare":
        for pair in args.pairs:
            for mode in COMPARISONS[pair][:2]:
                require(getattr(args, mode) is not None, f"Missing --{mode} player")
    failures = []
    saved = {}
    for pair in args.pairs:
        path = args.root.resolve() / pair
        if args.phase == "prepare":
            prepare(path, pair, args, plan)
            continue
        data = loads.read(path / "prepared.json")
        require(data["pair"] == pair, "Replaced comparison")
        verify_stereo(path, data, plan)
        saved[pair] = (path, data)
    if args.phase == "time":
        for path, data in saved.values():
            capture(path, data, plan, args)
    for pair, (path, data) in saved.items():
        result = analyze(path, data, plan)
        if args.phase == "time":
            save(path / "summary.json", result)
        else:
            require(loads.read(path / "summary.json") == json.loads(json.dumps(result)), "Summary mismatch")
            if args.counterpart is not None:
                verify_counterpart(args.counterpart, pair, data, result, plan)
        failures.extend((pair, k, v["blockers"]) for k, v in result.items() if v["blockers"])
    if failures:
        raise SystemExit(f"Regression gates: {failures}")


if __name__ == "__main__":
    main()
