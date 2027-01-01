"""Probe multiple indexed BLAS, shared skinning, bounded refits and live replacement."""
from copy import deepcopy
import json
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from plans import EXE, OUT, build, compile_case, file, put, reject, run

for source in ("Shapes", "Cut", "Rebuild", "Raster"):
    compile_case(source)
plan = json.loads(file("Shapes").read_bytes())
step = plan["steps"][4]
assert [(r["id"], r["mesh"]) for r in step["instances"]] == [(7, 0), (31, 0), (7, 1), (31, 1), (91, 2)]
assert [m["indices"]["first"] for m in step["meshes"]] == [12, 24, 0]
assert plan["resources"][11]["initial"] == [6, 7, 8, 8, 7, 9]
other = json.loads(file("Rebuild").read_bytes())
other["steps"][4].update(mode="update", budget=step["budget"])
assert other == plan, "Different source data, commands or shading"
raster = json.loads(file("Raster").read_bytes())
assert plan["steps"][:4] == raster["steps"] and plan["resources"][:11] == raster["resources"]

bad = [
    ("steps.4.instances.0.mesh", 3),
    ("steps.4.instances.4.mesh", 1),
    ("steps.4.meshes.1.indices.count", 8),
    ("steps.4.meshes.0.indices.first", 0),
    ("steps.4.meshes.1.indices.index", 2),
    ("steps.4.meshes.1.stream.count", 128),
    ("resources.11.initial.0", 10),
    ("steps.4.budget.primitives", 3),
    ("steps.4.mode", "rebuild"),
    ("steps.4.budget.updates", 0),
    ("steps.4.budget.scratchBytes", 0),
]
for path, value in bad:
    reject(plan, path, value)
print("Dual rejections", len(bad))
for limit in ("storage", "scratch"):
    trial = deepcopy(plan)
    trial["steps"][4]["budget"][limit + "Bytes"] = 1
    dest = put(limit, trial)
    run([EXE, dest, "--check"])
    run([*build, "--verify", dest])
run([EXE, file("Shapes"), "--off"])
sys.exit(subprocess.run([EXE, file("Shapes"), "--validate"], cwd=OUT, timeout=45).returncode)
