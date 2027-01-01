"""Replay the fixed performance policy for paused edits without changing the live trends ledger."""
import argparse
import csv
import itertools
import json
from pathlib import Path
import statistics
import subprocess
import sys
from startup_memory import counters

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from performance import trends
import workloads as w

LIMIT = 1000 / 90
SIDES = ("base", "repeat", "candidate")


def costs(rows):
    def samples(key):
        return trends.numbers([float(r[key]) for r in rows])
    frame = samples("frame_ms")
    data = dict(frame_p50=statistics.median(frame), frame_p95=trends.percentile(frame),
                frame_p99=trends.percentile(frame, .99), frame_worst=max(frame),
                miss=100 * sum(v > LIMIT for v in frame) / len(frame),
                busy=trends.percentile([max(0, f - wait) for f, wait in zip(frame, samples("wait_ms"), strict=True)]),
                gpu99=trends.percentile(samples("gpu_ms"), .99))
    for key in ("gpu", "skin", "shadow", "surface", "style", "filter", "wait", "physics",
                "animation", "prepare", "submit", "pose_stage", "forkjoin"):
        data[key] = trends.percentile(samples(key + "_ms"))
    for key in ("upload", "readback"):
        data[key] = statistics.fmean(samples("render_" + key + "_bytes")) / 1024
    return data


def surrounding(rows, cuts):
    # Measure time to each successive submission from the start of the
    # edit frame, including any wall-clock gap between the recorded frames.
    result = {}
    for offset in range(-1, 5):
        values = [rows[n+offset] for n in cuts]
        result[offset] = dict(frame=[float(r["frame_ms"]) for r in values],
                              wait=[float(r["wait_ms"]) for r in values],
                              gpu=[float(r["gpu_ms"]) for r in values],
                              busy=[float(r["frame_ms"])-float(r["wait_ms"]) for r in values])
        if offset >= 0:
            result[offset]["elapsed"] = [
                (int(r["frame_start_ns"]) - int(rows[n]["frame_start_ns"])) / 1e6 + float(r["frame_ms"])
                for n, r in zip(cuts, values, strict=True)]
    return result


def progress(profiles):
    result = {}
    for offset in range(-1, 5):
        def side(name):
            return [p["offsets"][offset] for p in profiles[name]]
        report = result[offset] = {}
        for key in side("base")[0]:
            a, b, c = ([statistics.median(r[key]) for r in side(name)] for name in SIDES)
            report[key] = dict(base=statistics.median(a), repeat=statistics.median(b), candidate=statistics.median(c),
                               paired=statistics.median(z-x for x,z in zip(a,c,strict=True)),
                               twin=statistics.median(z-y for y,z in zip(b,c,strict=True)),
                               bothLower=sum(z<x and z<y for x,y,z in zip(a,b,c,strict=True)))
    return result


def activation_phase(profiles, metric="gpu"):
    """Compare publication schedules without trimming any measured frames."""
    def series(sample, cuts):
        values = sample["series"][metric]
        return [values[cuts[0]], trends.percentile([values[i] for i in cuts]),
                trends.percentile([values[i+k] for i in cuts for k in range(-1, 5)])]

    def compare(before, after):
        a, b = before["cuts"], after["cuts"]
        def by_clock(source, target):
            times = target["starts"]
            return [min(range(len(times)), key=lambda k: abs(times[k] - source["starts"][i]))
                    for i in source["cuts"]]
        def subtract(x, y):
            return [a-b for a,b in zip(x, y, strict=True)]
        # A matched frame can contain a different scene version. These shifts
        # diagnose timing alignment only and must never replace a gate sample.
        original = series(before, a)
        candidate = series(after, b)
        before_shifted = series(before, b)
        to_before = by_clock(before, after)
        to_after = by_clock(after, before)
        w.require(all(min(cuts) > 0 and max(cuts)+4 < len(sample["starts"])
                      for cuts, sample in ((to_before, after), (to_after, before))),
                  "Time-matched window outside recorded frames")
        return dict(baseFrame=a[0], candidateFrame=b[0], baseMs=before["starts"][a[0]],
                    candidateMs=after["starts"][b[0]], actual=subtract(candidate, original),
                    baseShift=subtract(before_shifted, original),
                    atCandidateFrame=subtract(candidate, before_shifted),
                    atBaseFrame=subtract(series(after, a), original),
                    atCandidateClock=subtract(candidate, series(before, to_after)),
                    atBaseClock=subtract(series(after, to_before), original))

    first = "firstGPU" if metric == "gpu" else "first" + metric.title()
    data = dict(keys=[first, "editP95", "windowP95"], exclude_from_trends=True)
    for side in ("base", "repeat"):
        pairs = [compare(a, b) for a,b in zip(profiles[side], profiles["candidate"], strict=True)]
        def median(values):
            if isinstance(values[0], list):
                return list(map(statistics.median, zip(*values, strict=True)))
            return statistics.median(values)
        data[side] = dict(runs=pairs, median={k:median([row[k] for row in pairs]) for k in pairs[0]})
    return data


def details(profiles):
    memory = {side:[dict(directory=p["directory"], **p["memory"]) for p in group]
              for side,group in profiles.items()}
    # Keep the unsorted samples as well as paired deltas. A median alone
    # can fall between two disjoint sets of observed reservation sizes.
    differences = {}
    for field in profiles["base"][0]["memory"]:
        columns = ([row[field] for row in memory[side]] for side in SIDES)
        triples = list(zip(*columns, strict=True))
        differences[field] = dict(againstA=[z-x for x,y,z in triples], againstRepeat=[z-y for x,y,z in triples],
                                  repeatedA=[y-x for x,y,z in triples])
    clocks = {metric:activation_phase(profiles, metric) for metric in ("frame","wait","surface","submit")}
    return dict(memoryBytes=memory, deltasBytes=differences, intervalsMs=clocks)


def first_change(profiles):
    """Show whether the initial edit's cost was already present before publication."""
    # Use one gate window's worth of neighbours on each side. Clip only at
    # the start or the next edit: never index backwards into the last frame.
    width = 6

    def record(run):
        cuts = run["cuts"]
        first, second = cuts[:2]
        start, stop = max(0, first-width), min(first+1+width, second)
        values = {}
        for metric, series in run["series"].items():
            edits = [series[i] for i in cuts]
            before = statistics.median(series[start:first])
            after = statistics.median(series[first+1:stop])
            values[metric] = dict(before=before, first=edits[0], after=after,
                                  firstMinusBefore=edits[0]-before, firstMinusAfter=edits[0]-after,
                                  laterMedian=statistics.median(edits[1:]), laterMax=max(edits[1:]))
        return dict(directory=run["directory"], first=first, firstMs=run["starts"][first],
                    beforeCount=first-start, afterCount=stop-first-1, valuesMs=values)

    rows = {side:[record(run) for run in profiles[side]] for side in SIDES}

    def paired(side, reference):
        pairs = list(zip(rows[side], rows[reference], strict=True))
        return {metric:{k:statistics.median(a["valuesMs"][metric][k] - b["valuesMs"][metric][k]
                                            for a,b in pairs) for k in fields}
                for metric,fields in rows[side][0]["valuesMs"].items()}

    return dict(window=width, runs=rows, medianDeltaMs=dict(againstA=paired("candidate", "base"),
                againstRepeat=paired("candidate", "repeat"), repeatedA=paired("repeat", "base")))


def playback(out, case, sample, expected, delay=0):
    folder = out / sample["directory"]
    w.require(w.sha(folder / "result.json") == sample["digest"], "Modified observation")
    record = w.read(folder / "result.json")
    obs = record["observation"]
    w.require(record["work"] == expected and all(w.sha(folder / p) == h for p, h in obs["files"].items()),
              "Input, image or raw evidence changed")
    if "programs" in expected:
        side = "candidate" if sample["role"] == "candidate" else "base"
        w.require(obs["files"]["program.ir.json"] == expected["programs"][side], "Wrong side's program")
        batches = expected["cold"]["buffer_submits"]
        if isinstance(batches, dict):
            batches = batches[side]
        w.require(obs["start"]["buffer_submits"] == batches, "Startup submission count changed")
    with (folder / "frames.csv").open(encoding="utf-8-sig", newline="") as src:
        rows = list(csv.DictReader(src))
    n = len(rows)
    cuts = obs["cuts"]
    w.require(n == (2048 if case == "cast" else 1024) and len(cuts) == 6 and sorted(set(cuts)) == cuts,
              "Mismatched sample length or edit sequence")
    w.require(cuts[0] >= 1 and cuts[-1] + 4 < n and all(b-a >= 6 for a,b in itertools.pairwise(cuts)),
              "Overlapping edit windows")
    if delay:
        elapsed = (int(rows[cuts[0]]["frame_start_ns"]) - int(rows[0]["frame_start_ns"])) / 1e6
        w.require(case == "cast-16" and delay == 800 and cuts[0] >= 150 and elapsed >= delay,
                  "Delayed first edit was published too soon")
    epoch = 1
    for i, row in enumerate(rows):
        epoch += int(i in cuts)
        w.require(int(row["frame"]) == i and int(row["version"]) == (epoch << 40 | i)
                  and row["presented"] == "1" and row["tick"] == "0" and int(row["draws"]) > 0,
                  "Unexpected paused world")
    full = costs(rows)
    host = obs["host"]
    for key, (_, field, _, _, divisor) in trends.HOST.items():
        if host.get(field) is not None:
            full[key] = host[field] / divisor / (n if key in ("cpu", "cycles", "user", "kernel") else 1)
    scope = set()
    log = (folder / "playback.log").read_text(encoding="utf8")
    full.update(trends.interval(log, 0, n, scope))
    w.require(scope == {2} and trends.INTERVAL.keys() <= full.keys(), "Missing host counters")
    per_edit = {k:[float(rows[i][k+"_ms"]) for i in cuts]
                for k in ("frame", "gpu", "skin", "shadow", "surface", "style")}
    starts = [(int(r["frame_start_ns"]) - int(rows[0]["frame_start_ns"])) / 1e6 for r in rows]
    w.require(all(a < b for a,b in itertools.pairwise(starts)), "Frame timestamps out of order")
    return dict(all=full, edit=costs([rows[i] for i in cuts]), offsets=surrounding(rows, cuts), edits=per_edit,
                cuts=cuts, starts=starts, directory=sample["directory"], memory=counters(host, log),
                series={k:[float(r[k+"_ms"]) for r in rows] for k in ("gpu","frame","wait","surface","submit")},
                window=costs([row for i in cuts for row in rows[i-1:i+5]]))


def check(out, *, recheck=False, phase=False):
    manifest = out / ("recheck.json" if recheck else "measurements.json")
    report = w.read(manifest)
    delay = report.get("editDelayMs", 0)
    w.require(not delay or (recheck and delay == 800), "Diagnostic edits are excluded from the main gate")
    owner = report.get("kind") == "asset-owner-control"
    if "programs" in report or recheck:
        w.require(report.get("kind") in ("asset-transition", "asset-owner-control"),
                  "Unknown transition control")
        w.require(owner == ("owner" in report) == ("ownerDigest" in report) and
                  all(bool(item["poses"]) != owner for item in report["work"].values()),
                  "Wrong mode for actor evidence")
        # The compute playback harness has a local performance.py. Keep
        # its imports separate from the ledger's performance package.
        subprocess.run([sys.executable, "-B", str(Path(__file__).with_name("scene_stream.py")),
                        "--check-envelope", manifest.stem, "--out", str(out)], check=True)
    if owner:
        print("Separate owner control without actor CSV. Pose evidence belongs to the full verification.")
    runs = report["runs"]
    rounds = report["rounds"]
    orders = list(itertools.permutations(SIDES))
    cases = ("cast", "cast-16")
    if recheck:
        case = report["recheck"]
        w.require(case in cases, "Unknown case in isolated repeat")
        cases = (case,)
    if "programs" in report or recheck:
        w.require([(r["turn"],r["case"],r["role"]) for r in report["warmups"]] ==
                  [(-1, c, k) for c in cases for k in ("base", "candidate")], "Missing warmups")
        for r in report["warmups"]:
            playback(out, r["case"], r, report["work"][r["case"]], delay)
    expected = [(i, case, side) for i in range(rounds)
                for case in (cases if i % 2 == 0 else reversed(cases))
                for side in orders[i % len(orders)]]
    w.require(rounds >= 6 and rounds % 6 == 0 and expected == [(r["turn"], r["case"], r["role"]) for r in runs],
              "Unbalanced process order")
    data = dict(batch=w.sha(manifest), policy=w.sha(ROOT / "tools/performance/trends.py"),
                cases={}, failures=[])
    if delay:
        data.update(editDelayMs=delay)
    phases = dict(batch=data["batch"], policy=data["policy"], editDelayMs=delay, cases={})
    diagnostics = dict(phases, cases={}, exclude_from_trends=True)
    neighbors = dict(phases, cases={}, exclude_from_trends=True)
    for case in cases:
        profiles = {side: [playback(out, case, r, report["work"][case], delay) for r in runs
                           if r["case"] == case and r["role"] == side] for side in SIDES}
        if phase:
            phases["cases"][case] = activation_phase(profiles)
            diagnostics["cases"][case] = details(profiles)
            neighbors["cases"][case] = first_change(profiles)
        branch = data["cases"][case] = {}
        branch["progress"] = progress(profiles)
        if recheck:
            branch["sequences"] = {side:[p["edits"] for p in group] for side, group in profiles.items()}
        for profile in ("all", "edit", "window"):
            a, b, c = ([r[profile] for r in profiles[side]] for side in SIDES)
            baseline = dict(binary=report["binaries"]["base"]["exe"], values=trends.aggregate(a, b, a))
            candidate = dict(binary=report["binaries"]["candidate"]["exe"], values=trends.aggregate(a, b, c))
            verdict = {key: trends.changes([baseline, candidate], key) for key in candidate["values"]}
            p95 = candidate["values"]["frame_p95"]
            budget = dict(median=p95["value"], worstProcess=p95["hi"], limit=LIMIT, reserve30=LIMIT*.7,
                          within=p95["value"] <= LIMIT, withinReserve=p95["value"] <= LIMIT*.7)
            branch[profile] = dict(base=baseline, candidate=candidate, verdict=verdict, budget=budget)
            alarms = [key for key, result in verdict.items() if result["flag"] in ("regression", "drift")]
            if not budget["within"]:
                data["failures"].append([case, profile, "budget"])
            for key in alarms:
                if trends.COLUMNS[key]["gate"]:
                    data["failures"].append([case, profile, key])
            print(case, profile, "P95", p95["value"], "within 30% reserve", budget["withinReserve"],
                  "regressions", alarms)
    dest = out / ("recheck-costs.json" if recheck else "trends.json")
    dest.write_text(json.dumps(data, indent=2, allow_nan=False) + "\n", encoding="utf8")
    if phase:
        (out / "phase.json").write_text(json.dumps(phases, indent=2, allow_nan=False) + "\n", encoding="utf8")
        (out / "activation-details.json").write_text(
            json.dumps(diagnostics, indent=2, allow_nan=False) + "\n", encoding="utf8")
        (out / "activation-neighbors.json").write_text(
            json.dumps(neighbors, indent=2, allow_nan=False) + "\n", encoding="utf8")
    return data


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--phase", action="store_true", help="Also compare first-edit frame and clock alignment")
    mode = p.add_mutually_exclusive_group()
    mode.add_argument("--gate", action="store_true", help="Fail when a critical cost regresses or P95 misses 90 Hz")
    mode.add_argument("--recheck", action="store_true", help="Review a single diagnostic repeat separately")
    args = p.parse_args()
    result = check(args.out.resolve(), recheck=args.recheck, phase=args.phase)
    if args.gate and result["failures"]:
        raise SystemExit(f"Stream checks failed {result['failures']}")
