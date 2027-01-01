"""Separate compilation, Vulkan checks and paired timing of fixed workloads."""
import argparse
import copy
import hashlib
import json
import math
import os
from pathlib import Path
import shutil
import statistics
import subprocess
import tempfile

CASES = Path(__file__).resolve().parent
ENGINE = CASES.parents[2]
FIELDS = ["allocations", "allocatedBytes", "peakBytes", "uploadBytes", "pipelineBuilds", "pipelineHits",
          "draws", "dispatches", "guardDispatches", "warmDescriptorWrites", "steadyDescriptorWrites"]
KEYS = ["recordMs", "completeMs", "gpuMs"]
GROUPS = {
    "visibility": ("dense", "sparse", "sparse24", "sparse54", "sparse96", "sparse384"),
    "tables": ("maps16_0", "maps64_0", "maps256_0", "maps256_8", "maps256_64"),
}


def prepare(node, out, name, manifest, trials):
    plan = out / (name + ".ir.json")
    subprocess.run([node, ENGINE / "authoring/build.mjs", "--renderer", CASES / (name + ".ts"),
                    "--shaders", CASES / manifest, "--out", plan], check=True, cwd=out)
    document = json.loads(plan.read_bytes())
    if name == "TextureScale":
        for source in ("PaletteA", "PaletteB"):
            subprocess.run([node, ENGINE / "authoring/build.mjs", "--renderer", CASES / (source + ".ts"),
                            "--shaders", CASES / "shaders.json", "--out", out / (source + ".ir.json")],
                           check=True, cwd=out)
    outputs = {target["name"]: target for target in document["outputs"]}
    for trial, choices in trials.items():
        dest = out / trial
        dest.mkdir(exist_ok=True)
        shutil.copytree(out / ".studio/renderer", dest / ".studio/renderer", dirs_exist_ok=True)
        if name == "TextureScale" and not trial.endswith("_0"):
            for source in ("PaletteA.ir.json", "PaletteB.ir.json"):
                shutil.copyfile(out / source, dest / source)
        for side, variant in zip(("reference", "candidate"), choices, strict=True):
            selected = copy.copy(document)
            target = outputs[trial + "." + variant]
            for readback in (True, False):
                selected["outputs"] = [dict(target, readback=readback)]
                file = dest / (side + (".check" if readback else "") + ".ir.json")
                file.write_text(json.dumps(selected, separators=(",", ":")), encoding="utf8")


def interval(data):
    values = sorted(data)
    return {"median": statistics.median(values),
            "p95": values[math.ceil(.95 * len(values)) - 1], "p99": values[math.ceil(.99 * len(values)) - 1]}


SIDES = ("reference", "candidate")


def timing_samples(text):
    rows, budgets = [], {}
    for line in text.splitlines():
        fields = line.split()
        if fields[:1] == ["pair"]:
            assert int(fields[1]) == len(rows)
            values = list(map(float, fields[2:]))
            assert len(values) == 6 and all(math.isfinite(v) and v >= 0 for v in values)
            rows.append(values)
        elif fields[:1] == ["budget"]:
            budgets[SIDES[int(fields[1])]] = dict(zip(FIELDS, map(int, fields[2:]), strict=True))
    assert len(rows) == 65 and len(budgets) == 2
    return rows, budgets


def parse_log(trial, dest, text):
    rows, budgets = timing_samples(text)
    summary = {"case": trial, "pairs": len(rows), "warm": 8, "budgets": budgets}
    for i, side in enumerate(SIDES):
        summary[side] = {key: interval(row[j + 3 * i] for row in rows) for j, key in enumerate(KEYS)}
        summary[side]["plan"] = hashlib.sha256((dest / (side + ".ir.json")).read_bytes()).hexdigest()
    summary["pairedCandidateMinusReference"] = {
        key: interval(row[j + 3] - row[j] for row in rows) for j, key in enumerate(KEYS)
    }
    return summary


def run(trial, dest, exe, timed, archive=None):
    args = [exe, "--timing" if timed else "--check", dest]
    job = subprocess.run(args, capture_output=True, encoding="utf8", errors="replace", cwd=dest, timeout=300)
    folder = archive or dest
    log = folder / ("timing.log" if timed else "validation.log")
    log.write_text(job.stdout + job.stderr, encoding="utf8")
    job.check_returncode()
    if not timed:
        if trial == "maps256_8":
            # Only eight names are live. A typo targeting a discarded name
            # must still fail, or the producer silently disconnects.
            with tempfile.TemporaryDirectory(prefix="unused-map-") as temp:
                invalid = Path(temp) / "plan"
                shutil.copytree(dest, invalid)
                palette = invalid / "PaletteA.ir.json"
                source = json.loads(palette.read_bytes())
                source["outputs"][-1]["name"] = "live.typo"
                palette.write_text(json.dumps(source), encoding="utf8")
                result = subprocess.run([exe, "--check", invalid], capture_output=True, encoding="utf8",
                                        errors="replace", cwd=invalid, timeout=60)
                if not result.returncode or "Unknown port live.typo" not in result.stderr:
                    raise ValueError("Misspelled texture source did not fail closed")
        print(trial, "validated both graph outputs")
        return
    summary = parse_log(trial, dest, job.stdout)
    (folder / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf8")
    print(trial, summary["pairedCandidateMinusReference"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--node", default="node")
    parser.add_argument("--group", choices=["visibility", "tables"], default="visibility")
    parser.add_argument("mode", choices=["prepare", "check", "timing"])
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    sdk = str(Path(os.environ["VULKAN_SDK"]) / "Bin")
    os.environ["PATH"] = sdk + os.pathsep + os.environ["PATH"]
    os.environ["VK_ADD_LAYER_PATH"] = sdk
    cases = {key: ("direct", "selected") for key in GROUPS["visibility"]}
    program, manifest = "Scale", "visibility.json"
    if args.group == "tables":
        program, manifest = "TextureScale", "indexed.json"
        cases = {key: ("direct", "wide" if key.startswith("maps256") else "small")
                 for key in GROUPS["tables"]}
    if args.mode == "prepare":
        prepare(args.node, out, program, manifest, cases)
    else:
        for case in cases:
            run(case, out / case, args.exe.resolve(), args.mode == "timing")
