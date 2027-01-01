"""Compare stereo object coverage, alpha, prepass depth and shadow against two ray implementations."""
from copy import deepcopy
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2]/"trace"))
from plans import EXE, OUT, build, compile_case, file, put, reject, run

raster = compile_case("MaskRaster")
inline = compile_case("MaskQuery")
ray = compile_case("MaskHit")
single = compile_case("MaskSingle")
triple = compile_case("MaskTriple")
assert raster["steps"] == inline["steps"][:6]
assert raster["resources"] == inline["resources"][:len(raster["resources"])]
assert inline["steps"][:-1] == ray["steps"][:-1] and inline["resources"] == ray["resources"]
assert inline["outputs"] == ray["outputs"]
for plan, layers in ((single, 1), (ray, 2), (triple, 3)):
    assert plan["steps"][-1]["extent"] == [128, 64, layers]
    assert plan["steps"][4]["mask"] == (0 if layers == 1 else (1 << layers)-1)
assert [m["opaque"] for m in ray["steps"][6]["meshes"]] == [False, True]
for key, value in [("steps.7.hits.0.any.stage", "closesthit"),
                   ("steps.7.hits.0.any", ray["steps"][4]["fragment"]),
                   ("steps.6.instances.1.record", 1), ("steps.7.budget.payloadBytes", 3)]:
    reject(ray, key, value)
run([EXE, file("MaskHit"), "--off"])
unsupported = False
for name in ("MaskRaster", "MaskQuery", "MaskHit", "MaskSingle", "MaskTriple"):
    code = subprocess.run([EXE, file(name), "--validate"], cwd=OUT, timeout=45).returncode
    if code == 77:
        unsupported = True
    elif code:
        sys.exit(code)
if unsupported:
    sys.exit(77)

# A fully valid but deliberately different BLAS. The pixel oracle must catch
# that the any-hit shader is skipped even though color and depth still match.
opaque = deepcopy(ray)
opaque["steps"][6]["meshes"][0]["opaque"] = True
path = put("opaque", opaque)
run([*build, "--verify", path])
run([EXE, path, "--check"])
probe = subprocess.run([EXE, path, "--validate"], cwd=OUT, timeout=45,
                       capture_output=True, encoding="utf8", errors="replace")
assert probe.returncode == 1 and "Coverage: Masked surface mismatch" in probe.stderr, probe.stderr
print("Rejected opaque override", next(s for s in probe.stderr.splitlines() if s.startswith("mask pixel=")))
