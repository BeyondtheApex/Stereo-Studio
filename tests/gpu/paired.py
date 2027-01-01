"""Counterbalanced A/A/B GPU measurements with separate diagnostic processes."""
from collections import Counter
import csv
from hashlib import sha256
import itertools
import json
import math
import os
from pathlib import Path
from statistics import median
import subprocess
import sys

GPU = Path(__file__).resolve().parent
sys.path.insert(0, str(GPU.parent / "physics"))
from trace_allocations import compact_environment, compact_events

ORDERS = tuple(itertools.permutations(("base", "repeat", "candidate")))


def require(value, *reason):
    if not value:
        raise ValueError(reason)


def dump(path, value):
    path.write_text(json.dumps(value, indent=2, allow_nan=False) + "\n", encoding="utf8")


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def runtime(kind):
    env = {k: v for k, v in os.environ.items() if not k.startswith(("STUDIO_", "VK_APIDUMP_", "VK_LAYER_"))
           and k not in ("VK_INSTANCE_LAYERS", "VK_ADD_LAYER_PATH")}
    sdk = str(Path(env["VULKAN_SDK"]) / "Bin")
    env["PATH"] = sdk + os.pathsep + env["PATH"]
    env["VK_ADD_LAYER_PATH"] = sdk
    if kind == "verify":
        env.update(VK_LAYER_VALIDATE_SYNC="1", VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC="1")
    if "STUDIO_API_DUMP_DIR" in os.environ:
        env["STUDIO_API_DUMP_DIR"] = os.environ["STUDIO_API_DUMP_DIR"]
    return env


def execute(args, folder, kind):
    folder.mkdir(exist_ok=True, parents=True)
    env = runtime(kind)
    if kind == "api":
        env = compact_environment(folder, env)
    log = folder / "run.log"
    with log.open("wb") as report:
        proc = subprocess.run(args, cwd=folder, stdout=report, stderr=subprocess.STDOUT, env=env, timeout=120)
    if proc.returncode == 77:
        return None
    require(proc.returncode == 0, "Failed process", args, log.read_text(encoding="utf8", errors="replace")[-1400:])
    text = log.read_text(encoding="utf8", errors="replace")
    require("validation=" + str(int(kind == "verify")) in text, "Wrong layer mode", log)
    if kind == "api":
        calls(folder, save=True)
    return text


def calls(folder, *, save=False):
    with (folder / "api.txt").open(encoding="utf8", errors="replace") as f:
        counts = Counter(name for _, _, name, _ in compact_events(f))
    require(counts["vkCreateDevice"] and counts["vkDestroyDevice"], "Incomplete API dump", folder)
    receipt = folder / "calls.json"
    if save:
        dump(receipt, counts)
    elif receipt.exists():
        require(json.loads(receipt.read_bytes()) == dict(counts), "API count receipt changed", folder)
    return counts


def samples(folder, warmup, frames):
    with (folder / "samples.csv").open(encoding="utf8", newline="") as stream:
        rows = [{k: float(v) for k, v in row.items()} for row in csv.DictReader(stream)]
    require(len(rows) == frames and all(row["index"] == warmup + i for i, row in enumerate(rows)),
            "Invalid measured frame sequence", folder)
    require(all(math.isfinite(x) for row in rows for x in row.values()), "Non-finite sample", folder)
    return rows


def quantiles(rows, fields):
    report = {}
    for key in fields:
        values = sorted(row[key] for row in rows)
        require(values and values[0] >= 0, "Negative duration", key)
        report[key] = {"p50": median(values), "p95": values[math.ceil(.95 * len(values)) - 1]}
    return report


def schedule(cases, pairs):
    """Rotate process positions and the workloads receiving the first run."""
    for turn in range(pairs):
        for i in range(len(cases)):
            label, base, variant = cases[(i + turn) % len(cases)]
            for role in ORDERS[turn % len(ORDERS)]:
                yield label, turn, role, variant if role == "candidate" else base


def compare(records, fields, measures=("p50", "p95")):
    result = {}
    for label in sorted({r["case"] for r in records}):
        blocks = {}
        for r in records:
            if r["case"] != label:
                continue
            group = blocks.setdefault(r["turn"], {})
            require(r["role"] not in group, "Repeated process", label, r["turn"])
            group[r["role"]] = r["metrics"]
        result[label] = {"pairs": len(blocks)}
        for field in fields:
            for metric in measures:
                def times(role):
                    return [b[role][field][metric] for b in blocks.values()]
                base, repeat, candidate = map(times, ("base", "repeat", "candidate"))
                delta = [b - a for a, b in zip(base, candidate)]
                noise = [abs(b - a) for a, b in zip(base, repeat)]
                result[label][field + "_" + metric] = dict(
                    base=median(base), candidate=median(candidate), delta=median(delta),
                    control_abs=median(noise), faster=sum(x < 0 for x in delta))
    return result
