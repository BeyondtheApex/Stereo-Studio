"""Shared independent renderer-plan probes for geometry, mesh and ray shader groups."""
from copy import deepcopy
from hashlib import sha256
import json
import os
from pathlib import Path
import subprocess
import sys

HERE = Path(sys.argv[0]).resolve().parent
NODE, EXE, DEST = sys.argv[1:]
OUT = Path(DEST).resolve()
OUT.mkdir(parents=True, exist_ok=True)
os.environ["PATH"] = str(Path(os.environ["VULKAN_SDK"]) / "Bin") + os.pathsep + os.environ["PATH"]
os.environ["VK_ADD_LAYER_PATH"] = str(Path(os.environ["VULKAN_SDK"]) / "Bin")
build = [NODE, HERE.parents[3] / "authoring/build.mjs", "--renderer"]


def file(name):
    return OUT / (name + ".ir.json")


def run(args, bad=False):
    p = subprocess.run(args, cwd=OUT, capture_output=True, text=True, encoding="utf8", errors="replace", timeout=45)
    if p.returncode != int(bad) or (bad and args[0] == EXE and not any(s in p.stderr for s in ("Shapes:", "Garden:", "Tiles:", "Coverage:"))):
        raise AssertionError((args, p.returncode, p.stdout, p.stderr))
    if not bad:
        print(p.stdout, end="")


def put(name, data):
    file(name).write_text(json.dumps(data), encoding="utf8")
    return file(name)


def compile_case(source):
    args = [*build, HERE / (source + ".ts"), "--shaders", HERE / "shaders.json", "--out", file(source)]
    for call in (args, [*args, "--check"], [*build, "--verify", file(source)], [EXE, file(source), "--check"]):
        run(call)
    print(source, sha256(file(source).read_bytes()).hexdigest())
    return json.loads(file(source).read_bytes())


def reject(plan, path, value):
    trial = deepcopy(plan)
    fields = [int(k) if k.isdecimal() else k for k in path.split(".")]
    ref = trial
    for k in fields[:-1]:
        ref = ref[k]
    ref[fields[-1]] = value
    dest = put("bad", trial)
    run([EXE, dest, "--check"], bad=True)
    run([*build, "--verify", dest], bad=True)
