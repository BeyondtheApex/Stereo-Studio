"""Controlled stereo motion format comparison. Verification runs separately."""
import argparse
import csv
import itertools
import json
import math
from pathlib import Path
import shutil
import statistics
import subprocess

from formats import digest, equal_work

TAGS = ("wide", "repeat", "packed")
ORDERS = [*itertools.permutations(TAGS), TAGS, TAGS[::-1]]
FRAMES, WARM = 180, 30


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def read(p):
    return json.loads(p.read_bytes())


def save(p, data):
    with p.open("x", encoding="utf8") as f:
        json.dump(data, f, indent=2)


def files(folder):
    return {f.relative_to(folder).as_posix(): digest(f) for f in sorted(folder.rglob("*"))
            if f.is_file() and f != folder / "identity.json"}


def freeze(exe, source, folder):
    proof = read(source / "verification.json")
    require(digest(exe) == proof["executor"], "Use the verified image executable")
    plans = {}
    folder.mkdir(parents=True, exist_ok=False)
    shutil.copyfile(exe, folder / "images.exe")
    store = Path(".studio/renderer")
    (folder / store).mkdir(parents=True)
    for label in ("Wide", "Packed"):
        name = label + ".ir.json"
        require(proof["plans"][label] == digest(source / name), "Verification plan changed")
        plan = plans[label] = read(source / name)
        shutil.copyfile(source / name, folder / name)
        for p in plan["steps"]:
            for stage in ("vertex", "fragment"):
                key = p[stage]["module"]
                shader = store / (key + ".spv")
                require(digest(source / shader) == key, "Shader changed")
                shutil.copyfile(source / shader, folder / shader)
    equal_work(plans["Wide"], plans["Packed"])
    for name in ("verification.json", "verification.log"):
        shutil.copyfile(source / name, folder / name)
    save(folder / "identity.json", files(folder))


def trial(folder, stem, tag):
    plan = "Packed" if tag == "packed" else "Wide"
    csv_path = stem.with_suffix(".csv")
    exe = folder / "images.exe"
    completed = subprocess.run([exe, "--time", folder / (plan + ".ir.json"), csv_path],
                               capture_output=True, timeout=60, text=True, encoding="utf8", errors="replace")
    text = completed.stdout + completed.stderr
    stem.with_suffix(".log").write_text(text, encoding="utf8")
    require(completed.returncode == 0 and "validation=0" in text, text[-1600:])
    line, = [x for x in text.splitlines() if x.startswith("load_ms=")]
    metrics = {k: float(v) for k, v in (f.split("=") for f in line.split())}
    require(metrics["frames"] == FRAMES and metrics["slots"] == 2 and metrics["submissions"] == FRAMES and
            metrics["draws"] == 2 * FRAMES and metrics["peak"] > 0 and metrics["barriers"] > 0,
            "Different rendering work")
    with csv_path.open() as stream:
        rows = [{k: float(v) for k, v in r.items()} for r in csv.DictReader(stream)]
    require(len(rows) == FRAMES and all(all(math.isfinite(n) and n >= 0 for n in r.values()) and r["gpu"] > 0
                                        for r in rows), "Invalid timestamps")
    metrics["first_ms"] = rows[0]["elapsed"]
    for key in rows[0]:
        values = sorted(r[key] for r in rows[WARM:])
        for q in (50, 95, 99):
            metrics[f"{key}_p{q}"] = values[math.ceil(q / 100 * len(values)) - 1]
        metrics[f"{key}_over"] = sum(t > 1000 / 90 for t in values)
    return dict(tag=tag, csv=csv_path.name, digest=digest(csv_path), metrics=metrics)


def assess(runs):
    stable = ("frames", "slots", "submissions", "draws", "descriptors", "barriers", "driver", "api", "gpu_id")
    for key in stable:
        values = {trial[tag][key] for trial in runs for tag in TAGS}
        require(len(values) == 1, f"Unexpected {key} differences: {values}")
    for r in runs:
        require(r["wide"]["peak"] == r["repeat"]["peak"] > r["packed"]["peak"], "Unexpected memory costs")
    result = {}
    for key in runs[0]["wide"]:
        if key in stable:
            result[key] = runs[0]["wide"][key]
            continue
        a, b, c = [[r[tag][key] for r in runs] for tag in TAGS]
        noise = [abs(x - y) for x, y in zip(a, b)]
        delta = [z - x for x, z in zip(a, c)]
        result[key] = dict(wide=statistics.median(a), repeat=statistics.median(b), packed=statistics.median(c),
                           paired=statistics.median(delta), control=statistics.median(noise),
                           faster=sum(x < 0 for x in delta), over_control=sum(x > n for x, n in zip(delta, noise)))
        if key.endswith("_over"):
            result[key]["counts"] = dict(zip(TAGS, map(sum, (a, b, c))))
    return result


def measure(folder, out, reverse):
    identity = read(folder / "identity.json")
    require(identity == files(folder), "Changed test package")
    out.mkdir(parents=True, exist_ok=False)
    order = [row[::-1] for row in ORDERS[::-1]] if reverse else ORDERS
    report = dict(files=identity, reverse=reverse, frames=FRAMES, warm=WARM, order=order, trials=[])
    groups = []
    for i, labels in enumerate(order):
        row = {}
        for j, label in enumerate(labels):
            t = trial(folder, out / f"{i:02}-{j}-{label}", label)
            row[label] = t["metrics"]
            report["trials"].append(t)
        groups.append(row)
    require(files(folder) == identity, "Test package changed during timing")
    report.update(rows=groups, summary=assess(groups))
    save(out / "summary.json", report)
    print("frames", len(report["trials"]) * FRAMES, "peak", report["summary"]["peak"],
          "GPU p50", report["summary"]["gpu_p50"])


def combine(first, second, out):
    a, b = [read(d / "summary.json") for d in (first, second)]
    require(a["files"] == b["files"] and not a["reverse"] and b["reverse"] and
            len(a["trials"]) == len(b["trials"]) == 24 and
            [r[::-1] for r in a["order"][::-1]] == b["order"], "Unmatched runs")
    groups = []
    for folder, report in zip((first, second), (a, b)):
        sequence = iter(report["trials"])
        for order, row in zip(report["order"], report["rows"], strict=True):
            for label in order:
                t = next(sequence)
                require(t["tag"] == label and t["metrics"] == row[label] and
                        digest(folder / t["csv"]) == t["digest"], "Changed measurements")
            groups.append(row)
    save(out, dict(files=a["files"], frames=2 * 24 * FRAMES, summary=assess(groups)))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--freeze", nargs=2, type=Path, metavar=("EXE", "VERIFIED"))
    source.add_argument("--measure", type=Path)
    source.add_argument("--combine", nargs=2, type=Path)
    parser.add_argument("--reverse", action="store_true")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    if args.freeze:
        freeze(*args.freeze, args.out)
    elif args.measure:
        measure(args.measure.resolve(), args.out.resolve(), args.reverse)
    else:
        combine(*args.combine, args.out)
