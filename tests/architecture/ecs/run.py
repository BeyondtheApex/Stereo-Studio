"""Compare fixed lanes, 64-bit EnTT and a cached Flecs query, one fresh process per trial."""
from __future__ import annotations

import argparse
import hashlib
import itertools
import json
import math
import os
import platform
import statistics
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
WORK = Path(os.environ.get("FRAME_WORK", ROOT.parent / "engine-work"))
BACKENDS = ("flat", "entt", "flecs")
TIMINGS = ("setup_us", "advance_us", "write_us", "mutate_us", "privateSetup_B", "privateFinal_B")
EQUAL = ("count", "active", "edits", "ticks", "hash")


def summarize(runs: list[dict]) -> dict:
    values = {}
    for field in TIMINGS:
        seq = sorted(r[field] for r in runs)
        if not all(math.isfinite(v) for v in seq):
            raise ValueError(f"nonfinite {field}")
        values[field] = {"median": statistics.median(seq), "p95": seq[math.ceil(.95 * len(seq)) - 1]}
    return values


def run(binary: Path, ir: Path, copies: int, density: str, ticks: int, repeats: int) -> dict:
    world = json.loads(ir.read_bytes())["world"]["instances"]
    count = len(world) * copies
    active = (count + 1) // 2 if density == "dense" else copies * sum(o.get("mass", 0) > 0 for o in world)
    signature = {"count": count, "active": active, "edits": (count + 15) // 16, "ticks": ticks}
    trials = {name: [] for name in BACKENDS}
    orders = list(itertools.permutations(BACKENDS))
    for i in range(repeats):
        for name in orders[i % len(orders)]:
            cmd = [str(binary), str(ir), name, str(copies), density, str(ticks)]
            trial = json.loads(subprocess.check_output(cmd, timeout=120))
            signature.setdefault("hash", trial["hash"])
            if {key: trial[key] for key in EQUAL} != signature or trial["recycleChecked"] != (name != "flat"):
                raise ValueError(f"unexpected result {cmd}, expected {signature}, got {trial}")
            trials[name].append(trial)
    return dict(copies=copies, density=density, common=signature, trials=trials,
                summary={key: summarize(rows) for key, rows in trials.items()})


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--exe", type=Path, default=WORK / "architecture/build-ecs/ecs_compare.exe")
    p.add_argument("--ir", type=Path, default=ROOT / "creation/tidelight.ir.json")
    p.add_argument("--copies", type=int, nargs="+", default=[1, 32, 256])
    p.add_argument("--repeat", type=int, default=6, choices=range(1, 101))
    p.add_argument("--out", type=Path, required=True)
    a = p.parse_args()
    if a.out.exists():
        p.error("refusing to overwrite an existing report")
    if not all(0 < copies <= 1024 for copies in a.copies):
        p.error("copies must be between 1 and 1024")
    a.out.parent.mkdir(exist_ok=True, parents=True)
    for args in [("bad", 1, "scene", 1), ("entt", 0, "scene", 1), ("flecs", 1, "dense", 0),
                 ("flat", -1, "dense", 2), ("entt", 1, "bad", 2)]:
        bad = subprocess.run([str(a.exe), str(a.ir), *map(str, args)], timeout=10, capture_output=True)
        if bad.returncode != 1 or bad.stdout or not bad.stderr:
            raise AssertionError(f"invalid input not rejected cleanly {args}")
    report = {"cpu": platform.processor(), "platform": platform.platform(),
              "exe": str(a.exe), "binary": sha(a.exe), "ir": str(a.ir), "input": sha(a.ir),
              "repeat": a.repeat, "runs": []}
    for copies, density in itertools.product(a.copies, ("scene", "dense")):
        block = run(a.exe, a.ir, copies, density, max(64, 16000 // copies), a.repeat)
        report["runs"].append(block)
        for name, fields in block["summary"].items():
            print(copies, density, name, *(f"{fld['median']:.4f}" for fld in fields.values()), flush=True)
    if (report["binary"], report["input"]) != (sha(a.exe), sha(a.ir)):
        raise ValueError("executable or input changed during replay")
    with a.out.open("x", encoding="utf-8") as fd:
        json.dump(report, fd, indent=2, allow_nan=False)


if __name__ == "__main__":
    main()
