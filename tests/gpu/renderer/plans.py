"""Compile the public SDK, check hostile IR on CPU, then run real Vulkan pixels."""
import copy
import hashlib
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


def run(*args, reject=False):
    p = subprocess.run(args, cwd=OUT, capture_output=True, text=True, encoding="utf8", errors="replace", timeout=70)
    if reject:
        if p.returncode != 1 or (args[0] == EXE and "Renderer:" not in p.stderr):
            raise AssertionError((args, p.returncode, p.stdout, p.stderr))
    elif p.returncode:
        raise AssertionError((args, p.returncode, p.stdout, p.stderr))
    else:
        print(p.stdout, end="")
    return p.stderr if reject else p.stdout


def compile_case(name):
    dest = OUT / (name + ".ir.json")
    args = [*BUILD, CASES / (name + ".ts"), "--shaders", CASES / "shaders.json", "--out", dest]
    if name == "Compute":
        args += ["--emit-bindings", OUT / "bindings.ts"]
    run(*args)
    run(*args, "--check")
    run(*BUILD, "--verify", dest)
    run(EXE, "--check", dest)
    return json.loads(dest.read_text(encoding="utf8"))


def check(doc, good=False):
    trial = OUT / "trial.ir.json"
    trial.write_text(json.dumps(doc), encoding="utf8")
    return run(EXE, "--check", trial, reject=not good)


def mutate(doc, path, value):
    other = copy.deepcopy(doc)
    ref = other
    keys = [int(k) if k.isdecimal() else k for k in path.split(".")]
    for k in keys[:-1]:
        ref = ref[k]
    ref[keys[-1]] = value
    check(other)


run(NODE, CASES / "manifests.mjs")
triangle = compile_case("Triangle")
# Duplicate names compare decoded strings and must fail before shader installation.
ambiguous = OUT / "ambiguous.ir.json"
ambiguous.write_text(json.dumps(triangle).replace('"vertices":', r'"vertic\u0065s": 1, "vertices":', 1), encoding="utf8")
run(EXE, "--check", ambiguous, reject=True)
run(*BUILD, "--verify", ambiguous, reject=True)
ambiguous.write_text('[' * 48 + '0' + ']' * 48, encoding="utf8")
run(EXE, "--check", ambiguous, reject=True)
screen = compile_case("Fullscreen")
stream = compile_case("Stream")
for name, value in (
    ("steps.0.stream.attributes.1.location", 0),
    ("steps.0.stream.attributes.2.offset", 2),
    ("steps.0.stream.attributes.3.offset", 24),
    ("steps.0.vertexOffset", 0),
    ("steps.0.stream.stride", 20),
    ("steps.1.firstVertex", 2),
    ("resources.1.initial.0", 0),
):
    mutate(stream, name, value)
    run(*BUILD, "--verify", OUT / "trial.ir.json", reject=True)
mutate(stream, "steps.0.stream.attributes.2.scalar", "float32")
mutate(stream, "steps.0.stream.attributes.0.lanes", 1)
mutate(stream, "steps.0.stream.attributes.0.location", 7)
mutate(triangle, "steps.0.stream", stream["steps"][0]["stream"])
sampling = compile_case("Sampling")
args = sampling["steps"][1]["fragment"]["args"]
slots = {port["name"]: i for i, port in enumerate(args)}
for key, value in (("palette", "linear-clamp"), ("linearClamp", "unknown")):
    mutate(sampling, f"steps.1.fragment.args.{slots[key]}.sampler", value)
    run(*BUILD, "--verify", OUT / "trial.ir.json", reject=True)
mutate(sampling, "steps.0.depth.bias.slope", 1e80)
run(*BUILD, "--verify", OUT / "trial.ir.json", reject=True)
compute = compile_case("Compute")
arithmetic = compile_case("Arithmetic")
dead_arithmetic = copy.deepcopy(arithmetic)
dead_arithmetic["steps"][-1]["kernel"] = copy.deepcopy(compute["steps"][0]["kernel"])
for port in dead_arithmetic["steps"][-1]["kernel"]["args"]:
    port["view"]["count"] = 16
(OUT / "DeadArithmetic.ir.json").write_text(json.dumps(dead_arithmetic), encoding="utf8")
patch = compile_case("Patch")
assert patch["steps"][1]["kernel"]["args"][0]["access"] == "update"
mutate(patch, "steps", patch["steps"][1:])
stereo = compile_case("Stereo")
commands = compile_case("Commands")
assert "diagnostics" not in commands
mutate(commands, "diagnostics", dict(labels="on", graph=False, timing=False, resources=False))
run(*BUILD, "--verify", OUT / "trial.ir.json", reject=True)
run(EXE, OUT, "Diagnostics")
batches = compile_case("Batches")
for doc, count in ((triangle, 1), (batches, 0), (batches, 1), (batches, 3), (batches, 0xffffffff)):
    mutate(doc, "steps.0.drawCount", count)
    run(*BUILD, "--verify", OUT / "trial.ir.json", reject=True)
producer = compile_case("Produce")
consumer = compile_case("Consume")
mutate(consumer, "resources.1.external", False)
mutate(consumer, "resources.0.initial", list(range(12)))
mutate(consumer, "outputs.0.view.index", 0)
mutate(consumer, "steps.0.kernel.args.1.view.index", 0)
mutate(commands, "steps.2.groups.0", 0)
mutate(commands, "steps.2.indirect.count", 16)
mutate(commands, "steps.2.kernel.args.1.view.index", 4)
mutate(commands, "steps.10.indirect.count", 12)
mutate(commands, "steps.10.firstVertex", 1)
mutate(commands, "steps.9.target.count", 72)
for name, value in (
    ("steps.1.colors.0.load", "load"), ("steps.1.depth.store", False),
    ("steps.1.firstVertex", 2), ("steps.1.firstInstance", 0xffffffff),
    ("steps.2.viewport.x", 3), ("steps.2.depth.load", "discard"),
    ("steps.2.colors.1.store", False), ("steps.2.vertexOffset", 1),
    ("steps.1.mask", 1),
):
    mutate(stereo, name, value)
for name, value in (
    ("scene", {}), ("outputs", []), ("steps.0.vertices", -1),
    ("steps.0.vertex.stage", "fragment"), ("steps.0.vertex.module", "../bad"),
    ("steps.0.vertex.entry", "wrong"), ("steps.0.vertex.module", triangle["steps"][0]["fragment"]["module"]),
    ("steps.0.mask", 3), ("steps.0.colors.0.view.index", 1), ("resources.0.samples", 3),
    ("outputs.0.view.count", 0), ("resources.0.semantic", "depth"),
    ("resources.0.mips", 99), ("resources.0.external", True),
):
    mutate(triangle, name, value)
for version in (1, triangle["version"] + 1):
    mutate(triangle, "version", version)
    run(*BUILD, "--verify", OUT / "trial.ir.json", reject=True)
for name, value in (
    ("steps.0.kernel.args.0.binding", 2), ("steps.0.kernel.args.0.access", "write"),
    ("steps.0.kernel.args.0.view.index", 1), ("steps.0.kernel.args.1.view.index", 0),
    ("steps.0.kernel.args.1.name", "renamed"), ("steps.0.kernel.args.1.view.first", 4),
    ("steps.0.kernel.constants", [3]), ("resources.0.initial", [0]),
    ("resources.1.name", "arguments"), ("resources.1.external", True),
    ("resources.0.width", 0xffffffff), ("outputs.0.view.first", 0xffffffff),
):
    mutate(compute, name, value)
mutate(screen, "steps.0.fragment.args.0.access", "read")
assert [a["name"] for a in screen["steps"][0]["fragment"]["args"]] == ["inputColor"]
extra = dict(screen["steps"][0]["fragment"]["args"][0], binding=1, name="discardedGuide")
mutate(screen, "steps.0.fragment.args", [*screen["steps"][0]["fragment"]["args"], extra])
mutate(screen, "steps.0.fragment.args.0.view.index", 1)
mutate(screen, "resources.1.format", "r32-uint")
shadow = copy.deepcopy(triangle)
shadow["steps"].insert(0, dict(shadow["steps"][0], name="dead"))
assert "Admitted 1 steps" in check(shadow, good=True)
# Tamper with an installed module without touching the shared compiler cache.
module = OUT / ".studio/renderer" / (compute["steps"][0]["kernel"]["module"] + ".spv")
original = module.read_bytes()
try:
    module.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
    check(compute)
    run(*BUILD, "--verify", OUT / "Compute.ir.json", reject=True)
finally:
    module.write_bytes(original)
# Hash the independently validated failure fixture. A stale module digest
# would mask a missing entry or specialization check at native admission.
unbaked = copy.deepcopy(compute)
binary = OUT / "Unbaked.spv"
run("slangc", CASES / "Unbaked.slang", "-entry", "apply", "-stage", "compute",
    "-profile", "spirv_1_5", "-target", "spirv", "-fvk-use-entrypoint-name", "-o", binary)
run("spirv-val", "--target-env", "vulkan1.4", binary)
digest = hashlib.sha256(binary.read_bytes()).hexdigest()
(module.parent / (digest + ".spv")).write_bytes(binary.read_bytes())
unbaked["steps"][0]["kernel"]["module"] = digest
if "shader specializations must be baked" not in check(unbaked):
    raise ValueError("Renderer did not reject an unbaked specialization")
wrong_entry = copy.deepcopy(compute)
wrong_entry["steps"][0]["kernel"]["entry"] = "renamed"
if "SPIR-V entry mismatch" not in check(wrong_entry):
    raise ValueError("Renderer did not reject the mismatched compute entry")
# Cached handles must survive dynamic values and viewport changes without
# hiding per-pass limits. Static graphics state still identifies a new object.
def variant(name, src, update):
    doc = copy.deepcopy(src)
    update(doc)
    (OUT / (name + ".ir.json")).write_text(json.dumps(doc), encoding="utf8")


variant("CacheCompute", compute, lambda d: d["steps"][0]["kernel"].update(constants=[5, 13]))
variant("CacheOverflow", compute, lambda d: d["steps"][0].update(groups=[1, 0xffffffff, 1]))
variant("CacheViewport", triangle, lambda d: d["steps"][0].update(viewport=dict(x=0, y=0, width=48, height=32)))
variant("CacheFormat", triangle, lambda d: d["resources"][0].update(format="rgba16-float"))
variant("CacheBlend", triangle, lambda d: d["steps"][0]["colors"][0].update(blend="alpha"))
variant("CacheCull", triangle, lambda d: d["steps"][0].update(cull="front"))
variant("CacheLines", triangle, lambda d: d["steps"][0].update(topology="lines"))
variant("CacheDepth", stereo, lambda d: d["steps"][-1]["depth"].update(write=False))
variant("CacheCompare", stereo, lambda d: d["steps"][-1]["depth"].update(compare="greater"))
variant("CacheMask", stereo, lambda d: d["steps"][-1].update(mask=1))
variant("CacheOffset", stream, lambda d: d["steps"][0]["stream"]["attributes"][0].update(offset=16))
variant("CacheSampler", sampling, lambda d: d["steps"][1]["fragment"]["args"][slots["linearClamp"]].update(sampler="nearest-clamp"))
variant("CacheBias", sampling, lambda d: d["steps"][0]["depth"]["bias"].update(constant=0))
variant("CacheSlope", sampling, lambda d: d["steps"][0]["depth"]["bias"].update(slope=1.6))
run(EXE, OUT)
