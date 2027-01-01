"""Exercise the typed SDK, independent native admission, and real pipeline modes."""
import copy
import json
import os
from pathlib import Path
import subprocess
import sys

CASES = Path(__file__).resolve().parent
ENGINE = CASES.parents[2]
NODE, EXE, DEST = sys.argv[1:]
OUT = Path(DEST).resolve()
OUT.mkdir(parents=True, exist_ok=True)
os.environ["PATH"] = str(Path(os.environ["VULKAN_SDK"]) / "Bin") + os.pathsep + os.environ["PATH"]
os.environ["VK_ADD_LAYER_PATH"] = str(Path(os.environ["VULKAN_SDK"]) / "Bin")
BUILD = [NODE, ENGINE / "authoring/build.mjs", "--renderer"]


def run(*args, reject=False, optional=False):
    p = subprocess.run(args, cwd=OUT, capture_output=True, text=True, encoding="utf8", errors="replace", timeout=70)
    if optional and p.returncode == 77:
        print("Device lacks requested features", args[-1])
        return None
    if p.returncode != int(reject) or (reject and args[0] == EXE and "Ray plan:" not in p.stderr):
        raise AssertionError((args, p.returncode, p.stdout, p.stderr))
    if not reject:
        print(p.stdout, end="")
    return p.stdout


def program(name):
    return OUT / (name + ".ir.json")


def compile_case(name, session=False):
    dest = program(name)
    args = [*BUILD, CASES / (name + ".ts"), "--shaders", CASES / "shaders.json", "--out", dest]
    run(*args)
    run(*args, "--check")
    run(*BUILD, "--verify", dest)
    if not session:
        run(EXE, dest, "--check")
    return json.loads(dest.read_text(encoding="utf8"))


def write(name, doc):
    trial = program(name)
    trial.write_text(json.dumps(doc), encoding="utf8")
    return trial


def invalid(doc, path, value, sdk=False):
    other = copy.deepcopy(doc)
    ref = other
    keys = [int(k) if k.isdecimal() else k for k in path.split(".")]
    for k in keys[:-1]:
        ref = ref[k]
    if value is None:
        del ref[keys[-1]]
    else:
        ref[keys[-1]] = value
    trial = write("invalid", other)
    run(EXE, trial, "--check", reject=True)
    if sdk:
        run(*BUILD, "--verify", trial, reject=True)


known = compile_case("Known")
dynamic = compile_case("Dynamic")
published = compile_case("Published")
compile_case("Observed", session=True)
malformed = [
    ("steps.0.meshes.0.count", 4), ("steps.0.meshes.0.count", 6), ("steps.0.meshes.0.stride", 13),
    ("steps.0.meshes.0.stream.count", 32), ("steps.0.instances", []), ("steps.0.meshes", []),
    ("steps.0.instances.0.mesh", 1, True), ("steps.0.budget", {"updates": 1}, True),
    ("steps.0.instances.0.mask", 256), ("steps.0.instances.0.id", 1 << 24),
    ("steps.0.instances.0.transform", [0] * 12, True),
    ("steps.1.kernel.args.0.acceleration", 1, True), ("steps.1.kernel.args.0.acceleration", None),
    ("steps.1.kernel.args.1.acceleration", 0),
    ("steps.2.fragment.args.0.acceleration", 1), ("steps.2.fragment.args.0.access", "read"),
    ("steps.3.generation.args.0.view", known["steps"][0]["meshes"][0]["stream"]),
    ("steps.3.generation.entry", "inspectHierarchy", True),
    ("steps.3.generation.module", known["steps"][1]["kernel"]["module"]),
    ("steps.3.misses", []), ("steps.3.hits", []), ("steps.3.recursion", 0),
    ("steps.3.hits.0.closest.stage", "miss"), ("steps.3.misses.0.module", "1" * 64),
    ("steps.3.extent", [0, 1, 1]), ("steps.3.extent", [65536, 65536, 1], True),
    ("steps.5.indirect.count", 16), ("resources.4.initial", None, True),
]
for item in malformed:
    invalid(known, *item)
invalid(dynamic, "steps.1.mode", "fixed", True)
invalid(dynamic, "steps.1.meshes.0.stream.index", 0)
invalid(published, "steps.3.kernel.args.0.acceleration", 3)
invalid(published, "steps.4.generation.args.0.acceleration", 3)
invalid(published, "steps.5.fragment.args.0.acceleration", 3)
print("Rejected renderer ray plans", len(malformed) + 5)

# Keep all programs in the source IR. Dead paths must not request device features.
write("Query", dict(known, outputs=known["outputs"][:2]))
trace = dict(known, outputs=known["outputs"][2:3])
write("Trace", trace)
for name, field, value in (("Oversized", "extent", [0xffffffff, 1, 1]), ("Recursion", "recursion", 0xffffffff)):
    other = copy.deepcopy(trace)
    other["steps"][3][field] = value
    write(name, other)
other = copy.deepcopy(trace)
other["steps"][3]["misses"] *= 2
other["steps"][3]["hits"] *= 2
write("Groups", other)
culled = dict(known, outputs=[dict(name="vertices", view=known["steps"][0]["meshes"][0]["stream"], readback=True)])
assert "Admitted 0 steps 000" in run(EXE, write("Culled", culled), "--check")
table = copy.deepcopy(dynamic)
table["steps"][0] = dict(op="acquire", name="unused")
table["resources"][1]["external"] = True
write("Table", table)
dynamic["steps"][1]["mode"] = "rebuild"
write("Rebuild", dynamic)

run(EXE, program("Known"), "off")
run(EXE, program("Culled"), "Culled")
modes = ("Query", "Trace", "Known", "Dynamic", "Rebuild", "Table", "Peer", "Dedicated")
done = []
for mode in modes:
    source = "Published" if mode in ("Peer", "Dedicated") else mode
    if run(EXE, program(source), mode, optional=True) is not None:
        done.append(mode)
print("Executed", done)
if len(done) != len(modes):
    sys.exit(77)
