"""Recheck matched installations and separate setup, warmup, steady and lifetime counters."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import statistics

from provider_cost import check_solver, loads, require, trends


def scalar(log, pattern):
    found = re.findall(pattern, log, re.MULTILINE)
    require(len(found) == 1 and float(found[0]) > 0, "Missing setup counter "+pattern)
    return float(found[0])


def matched(arms):
    a, b, c = arms
    return dict(A=statistics.median(a), repeat=statistics.median(b), C=statistics.median(c),
                paired=statistics.median(z-(x+y)/2 for x, y, z in zip(a, b, c, strict=True)),
                spread=max(abs(x-y) for x, y in zip(a, b, strict=True)))


def compare(raw, frozen):
    inputs = loads.read(raw)
    cases = loads.validate(frozen)["cases"]
    groups = trends.read_batch(raw, frozen, inputs["cpu"])
    require(not inputs.get("physx") and inputs.get("deployment") == "installed" and
            set(groups) == {"rigid", "mixed"}, "Expected two installed executable-only controls")
    subject = {k: inputs[k] for k in ("machine", "players", "workload", "caseSources", "settings",
                                      "cpu", "frozen", "stereo", "rounds", "deployment")}
    result = dict(raw=loads.sha(raw), subject=subject, reverse=inputs["args"]["reverse"], cases={})
    for case, (settings, anchor, current) in groups.items():
        require(settings["hostScopeVersion"] == 2, "Expected nested main-thread measurements")
        frames = cases[case]["frames"]
        warm = inputs["settings"]["warmup"]
        arms = {tag: {} for tag in "ABC"}
        for run in inputs["runs"]:
            if run["case"] != case:
                continue
            tag, rep = run["version"], run["rep"]
            out = raw.parent / f"{case}-{tag}-{rep:02d}"
            log = (out/"output.log").read_text(encoding="utf8", errors="replace")
            check_solver(log, case, frames, inputs["settings"])
            steady = trends.interval(log, warm, frames-warm)
            cycles = run["host"]["cycles"]/1e6
            outside = cycles - steady["intervalCycles"]*(frames-warm)
            require(outside > 0, "Nested counter exceeds process lifetime")
            arms[tag][rep] = dict(
                programMs=scalar(log, r"^program=.* load_ms=([.0-9]+)"),
                solverPrewarmMs=scalar(log, r"^warmup_physics_steps=\d+ load_ms=([.0-9]+)"),
                slotPrewarmMs=scalar(log, r"^warmup_render_slots=\d+ frame_buffers_ms=([.0-9]+)"),
                lifetimeMillionCycles=cycles, outsideSteadyMillionCycles=outside, **steady)
        samples = {k: [[arms[tag][i][k] for i in range(inputs["rounds"])] for tag in "ABC"]
                   for k in arms["A"][0]}
        windows = {k: matched(v) for k, v in samples.items()}
        changes = {k: trends.changes([anchor, current], k) for k in current["values"]}
        blockers = [k for k, change in changes.items() if trends.COLUMNS[k]["gate"]
                    and change["flag"] in ("drift", "regression")]
        if current["values"]["frame_p95"]["value"] > inputs["settings"]["budgetMs"]*.7:
            blockers.append("30% headroom")
        result["cases"][case] = dict(warm=warm, frames=frames-warm, scope=loads.identity(settings),
                                     samples=samples, windows=windows,
                                     anchor=anchor["values"], current=current["values"],
                                     changes=changes, blockers=blockers)
    return result


def verify_pair(primary, other):
    require(primary["subject"] == other["subject"] and primary["raw"] != other["raw"] and
            type(primary["reverse"]) is bool and other["reverse"] is not primary["reverse"] and
            type(other["reverse"]) is bool and primary["cases"].keys() == other["cases"].keys(),
            "Expected the same installations and fixtures in opposite orders")
    for name, row in primary["cases"].items():
        previous = other["cases"][name]
        require(previous["scope"] == row["scope"] and previous["frames"] == row["frames"] and
                previous["warm"] == row["warm"], f"Changed device, trajectory or clock in {name}")
        require(not previous["blockers"], f"Unresolved {name} baseline gate")
        row["both"] = {key: matched([a+b for a, b in zip(data, previous["samples"][key], strict=True)])
                       for key, data in row["samples"].items()}
        row["reviewedTwice"] = sorted(k for k, v in row["changes"].items()
                                      if v["flag"] == previous["changes"][k]["flag"] == "review")
    primary["counterpart"] = other["raw"]


if __name__ == "__main__":
    cmd = argparse.ArgumentParser(description=__doc__)
    cmd.add_argument("--results", type=Path, required=True)
    cmd.add_argument("--frozen", type=Path, required=True)
    cmd.add_argument("--out", type=Path, required=True)
    cmd.add_argument("--counterpart", type=Path, help="Same two installations in reverse order")
    cmd.add_argument("--verify", action="store_true")
    args = cmd.parse_args()
    report = compare(args.results.resolve(), args.frozen.resolve())
    if args.counterpart:
        verify_pair(report, compare(args.counterpart.resolve(), args.frozen.resolve()))
    if args.verify:
        require(loads.read(args.out) == report, "Changed allocation cost report")
    else:
        args.out.write_text(json.dumps(report, indent=2, allow_nan=False)+"\n", encoding="utf8")
    for name, row in report["cases"].items():
        print(name, "P95", row["current"]["frame_p95"]["value"], "blockers", row["blockers"])
        if args.counterpart:
            print(name, "review in both orders", row["reviewedTwice"])
    require(not any(row["blockers"] for row in report["cases"].values()), "Review the cost comparison")
