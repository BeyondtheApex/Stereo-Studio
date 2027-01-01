"""Validate the public mesh path against the same indexed visibility results."""
from hashlib import sha256
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2]/"trace"))
from plans import EXE, HERE, OUT, compile_case, file, reject, run

names = []
small = {}
for n in (8, 64):
    base = compile_case(f"Index{n}")
    names.append(f"Index{n}")
    for label in ("Direct", "Indirect", "Task", "TaskIndirect", *(("Overflow",) if n == 8 else ())):
        name = f"{label}{n}"
        plan = compile_case(name)
        names.append(name)
        # The geometry, textures, materials, transforms, culling and targets
        # must match exactly. Only a packed grid and the draw may differ.
        assert plan["resources"][:len(base["resources"])] == base["resources"]
        assert plan["steps"][:len(base["steps"])-1] == base["steps"][:-1]
        assert plan["outputs"] == base["outputs"]
        for key in ("mask", "fragment", "colors"):
            assert plan["steps"][-1][key] == base["steps"][-1][key]
        if n == 8:
            small[label] = plan
            small["Index"] = base

plan = small["TaskIndirect"]
draw = plan["steps"][-1]
task = draw["mesh"]["task"]
indexed = small["Index"]["steps"][-1]
bad = [
    ("vertex", indexed["vertex"]),
    ("mesh", None),
    ("mesh.groups", [0, 1, 1]),
    ("mesh.groups", [65536, 65536, 1]),
    ("mesh.task.stage", "mesh"),
    ("mesh.task.args.0.access", "write"),
    ("mesh.shader.stage", "vertex"),
    ("mesh.shader", small["Direct"]["steps"][-1]["mesh"]["shader"]),
    ("mesh.task", None),
    ("topology", "lines"),
    ("indices", indexed["indices"]),
    ("firstVertex", 1),
    ("firstInstance", 1),
    ("vertexOffset", -1),
    ("vertices", 3),
    ("instances", 1),
    ("indirect", indexed["indirect"]),
]
for name in ("wrongPayload", "dynamicChild"):
    spv = OUT/"rejected.spv"
    run(["slangc", HERE/"Rejected.slang", "-target", "spirv", "-profile", "spirv_1_5",
         "-matrix-layout-column-major", "-fvk-use-entrypoint-name", "-entry", name, "-o", spv])
    run(["spirv-val", "--target-env", "vulkan1.4", spv])
    module = sha256(spv.read_bytes()).hexdigest()
    spv.replace(OUT/".studio"/"renderer"/(module+".spv"))
    bad.append(("mesh.task", dict(task, entry=name, module=module)))
for path, value in bad:
    reject(plan, "steps.2."+path, value)
for field in ("vertices", "instances"):
    reject(small["Index"], "steps.1."+field, 0)
print("Dual rejections", len(bad)+2)
run([EXE, file("TaskIndirect8"), "--off"])
unsupported = False
for name in names:
    code = subprocess.run([EXE, file(name), "--validate"], cwd=OUT, timeout=45).returncode
    if code == 77:
        unsupported = True
    elif code:
        sys.exit(code)
sys.exit(77 if unsupported else 0)
