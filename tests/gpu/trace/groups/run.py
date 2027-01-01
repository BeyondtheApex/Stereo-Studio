"""Compare any-hit coverage and procedural shadows with inline and callable materials."""
from copy import deepcopy
from hashlib import sha256
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from plans import EXE, HERE, OUT, build, compile_case, file, put, reject, run

plan = compile_case("Callable")
inline = compile_case("Inline")
raster = compile_case("Raster")
assert plan["resources"] == inline["resources"]
assert plan["steps"][:2] == inline["steps"][:2]
assert raster["resources"] == plan["resources"][:7] and raster["steps"] == plan["steps"][:1]
hierarchy, trace = plan["steps"][1:]
assert not hierarchy["meshes"][0]["opaque"] and hierarchy["meshes"][1]["kind"] == "aabbs"
bad = [
    ("steps.1.instances.0.record", 1),
    ("steps.1.instances.1.record", 0),
    ("steps.1.instances.1.record", 2),
    ("steps.1.instances.1.record", 64),
    ("steps.1.meshes.1.stride", 28),
    ("steps.1.meshes.1.indices", hierarchy["meshes"][1]["stream"]),
    ("steps.1.meshes.1.stream.first", 4),
    ("resources.7.initial.2", 0x7f800000),
    ("resources.7.initial.4", 0x3f800000),
    ("steps.2.recursion", 1),
    ("steps.2.callables", []),
    ("steps.2.callables.0", trace["misses"][0]),
    ("steps.2.hits.0.any", trace["hits"][0]["closest"]),
    ("steps.2.hits.1.intersection", trace["hits"][0]["any"]),
    ("steps.2.hits.0.intersection", trace["hits"][1]["intersection"]),
    ("steps.2.budget.payloadBytes", 12),
    ("steps.2.budget.callableBytes", 12),
    ("steps.2.budget.attributeBytes", 4),
]
# Link valid, independently compiled SPIR-V with deliberately incompatible
# records. Equal byte sizes do not imply equal ray interfaces.
for location, name in (("generation", "outOfBounds"), ("generation", "badMissIndex"),
                       ("generation", "dynamicIndex"), ("misses.0", "wrongPayload"),
                       ("callables.0", "wrongCallable"), ("hits.1.intersection", "wrongAttributes")):
    source = trace
    for k in location.split("."):
        source = source[int(k) if k.isdecimal() else k]
    spv = OUT/"candidate.spv"
    run(["slangc", HERE/"Rejected.slang", "-target", "spirv", "-profile", "spirv_1_5",
         "-matrix-layout-column-major", "-fvk-use-entrypoint-name", "-entry", name, "-o", spv])
    run(["spirv-val", "--target-env", "vulkan1.4", spv])
    module = sha256(spv.read_bytes()).hexdigest()
    spv.replace(OUT/".studio"/"renderer"/(module+".spv"))
    bad.append(("steps.2."+location, dict(source, entry=name, module=module)))
for path, value in bad:
    reject(plan, path, value)
print("Dual rejections", len(bad))
for name, limit in (("sbt", "tableBytes"), ("stack", "stackBytes")):
    trial = deepcopy(plan)
    trial["steps"][2]["budget"][limit] = 1
    dest = put(name, trial)
    run([EXE, dest, "--check"])
    run([*build, "--verify", dest])
run([EXE, file("Callable"), "--off"])
sys.exit(subprocess.run([EXE, file("Callable"), "--validate"], cwd=OUT, timeout=45).returncode)
