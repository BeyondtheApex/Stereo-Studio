"""Check descriptor reflection, device gating and mixed-scene equivalence."""
import copy
import json
import os
from pathlib import Path
import subprocess
import sys

CASES = Path(__file__).resolve().parent
ENGINE = CASES.parents[2]
NODE, ADMIT, EXE, DEST = sys.argv[1:]
OUT = Path(DEST).resolve()
OUT.mkdir(parents=True, exist_ok=True)
SDK = str(Path(os.environ["VULKAN_SDK"]) / "Bin")
os.environ["PATH"] = SDK + os.pathsep + os.environ["PATH"]
os.environ["VK_ADD_LAYER_PATH"] = SDK
BUILD = [NODE, ENGINE / "authoring/build.mjs", "--renderer"]


def run(*args, reject=False):
    job = subprocess.run(args, cwd=OUT, capture_output=True, encoding="utf8", errors="replace", timeout=90)
    if reject:
        if job.returncode != 1 or "Renderer:" not in job.stderr:
            raise AssertionError((args, job.stdout, job.stderr))
    elif job.returncode:
        raise AssertionError((args, job.stdout, job.stderr))
    else:
        print(job.stdout, end="", flush=True)
        return job.stdout


def store(key, data):
    f = OUT / (key + ".ir.json")
    f.write_text(json.dumps(data, separators=(",", ":")), encoding="utf8")
    return f


def tables(doc):
    for op in doc["steps"]:
        for arg in op["fragment"]["args"]:
            if "views" in arg:
                yield arg


def prepare(doc):
    programs = {(op["fragment"]["entry"], len(arg["views"])) for op in doc["steps"]
                for arg in op["fragment"]["args"] if "views" in arg}
    assert len(programs) == 14
    for key, count in (("Direct", 0), ("Small", 16), ("Wide", 256)):
        variant = copy.deepcopy(doc)
        variant["outputs"] = [v for v in variant["outputs"] if v["name"].startswith(key.lower() + ".")]
        assert len(variant["outputs"]) == 11
        run(ADMIT, "--check", store(key, variant))
        if count:
            first = next(i for i, resource in enumerate(variant["resources"]) if resource["name"] == "base.0")
            for arg in tables(variant):
                items = arg["views"]
                if len(items) == count and items[0]["index"] == first:
                    items[0], items[2] = items[2], items[0]
            run(ADMIT, "--check", store("Swap" + str(count), variant))


def reject(doc, edit):
    other = copy.deepcopy(doc)
    edit(next(tables(other)))
    run(ADMIT, "--check", store("invalid", other), reject=True)


def rejected_entry(entry, stage):
    file = OUT / "bad-entry.json"
    file.write_text(json.dumps({"failure": {"file": str(CASES / "InvalidTables.slang"),
                                             "stage": stage, "entry": entry}}), encoding="utf8")
    job = subprocess.run([*BUILD, CASES / "Tables.ts", "--shaders", file, "--types-only"],
                         cwd=OUT, capture_output=True, encoding="utf8", errors="replace", timeout=90)
    if job.returncode != 1 or "fixed array of sampled images at " + entry not in job.stderr:
        raise AssertionError((entry, job.stdout, job.stderr))


limits = OUT / "Limits.ir.json"
run(*BUILD, CASES / "Limits.ts", "--shaders", CASES / "limits.json", "--out", limits)
run(ADMIT, "--check", limits)
plan = OUT / "Tables.ir.json"
args = [*BUILD, CASES / "Tables.ts", "--shaders", CASES / "indexed.json", "--out", plan]
run(*args)
run(*args, "--check")
run(*BUILD, "--verify", plan)
doc = json.loads(plan.read_bytes())
prepare(doc)
reject(doc, lambda a: a["views"].pop())
reject(doc, lambda a: a["views"].append(a["views"][0]))
reject(doc, lambda a: a.update(view=a["views"][0]))
reject(doc, lambda a: a.update(view=a.pop("views")[0]))
reject(doc, lambda a: a.update(access="write"))
reject(doc, lambda a: a["views"][0].update(index=0))
reject(doc, lambda a: a["views"][0].update(first=1))
reject(doc, lambda a: a.update(acceleration=0))
rejected_entry("wrongKind", "fragment")
rejected_entry("tooMany", "fragment")
rejected_entry("mutableImages", "compute")
result = run(EXE, OUT)
(OUT / "table-device.log").write_text(result, encoding="utf8")
