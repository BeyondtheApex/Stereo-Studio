"""Compare the Vulkan graph with a round trip through the real D3D12 queue."""
import hashlib
import json
import shutil
import os
from pathlib import Path
import sys

ADAPTER, RELAY, TEST = map(Path, sys.argv[-3:])
del sys.argv[-3:]
import external as e

e.LIBS["prism"] = ADAPTER
e.LIBS["relay"] = RELAY


def plans():
    e.offline()
    graph = e.bake("Prism", ["prism"])
    for prefix, mode in (("", "prism"), ("Relay", "relay")):
        e.bake(prefix + "Expose", [mode], publish=True)
        for behavior in (1, 2, 3):
            e.bake(prefix + "Fault" + str(behavior), [mode], queueFault=dict(sequence=2, behavior=behavior))
        e.bake("Clock-" + mode, [mode], entry="Clock")
        e.bake(prefix + "Mono", [mode], 1)
        e.bake(prefix + "Swapped", [mode], reverse=True)
        e.bake(prefix + "Separate", [mode], separate=True, batchWidth=1)
        e.bake(prefix + "Quad", [mode], layers=4, separate=True)
    e.bake("Control", ["control"])
    e.bake("Relay", ["relay"])
    for filename in ("Inputs.ts", "Inputs.slang"):
        shutil.copyfile(e.CASES / filename, e.ROOT / filename)
    shaders = e.ROOT / "shaders.json"
    spec = json.loads(shaders.read_bytes())
    spec["flatten"] = dict(file="Inputs.slang", stage="compute", entry="flatten")
    e.write(shaders, spec)
    for mode in ("control", "prism", "relay"):
        e.bake("Inputs-" + mode, [mode], 1, entry="Inputs")
    for behavior in (4, 5):
        e.bake("Fault" + str(behavior), ["prism"], queueFault=dict(sequence=1 if behavior == 4 else 2, behavior=behavior))
    assert not list(e.ROOT.rglob("*.dll"))
    e.run(*e.BUILD, "--verify", graph)
    e.install("prism")
    e.install("relay")
    e.install("common")
    return graph


def reject_queue_images(plan):
    dedicated = "external submission needs a dedicated local resource"
    shape = "invalid pass image shape"
    cases = [
        ("imported", {"external": True}, dedicated),
        ("mips", {"mips": 2}, dedicated),
        ("msaa", {"samples": 4}, dedicated),
        ("depth", {"format": "depth32-float", "semantic": "depth"}, dedicated),
        ("cube", {"cube": True, "width": 16, "height": 16, "layers": 6}, shape),
        ("volume", {"depth": 4, "layers": 1}, shape),
    ]
    original = plan.read_bytes()
    for name, changes, diagnostic in cases:
        graph = json.loads(original)
        step = next(s for s in graph["steps"] if s["op"] == "external")
        target = next(p for p in step["bindings"][0]["ports"] if p["name"] == "target")
        graph["resources"][target["view"]["index"]].update(changes)
        path = e.ROOT / f"unsupported-{name}.ir.json"
        e.write(path, graph)
        e.run(*e.BUILD, "--verify", path, reject=diagnostic)
        e.run(e.EXE, "--check", path, reject=diagnostic)


def converted_inputs():
    # -Z is cube face 5. Slice 1 supplies 33. The vertex-colored mip
    # and MSAA resolve contribute y and x. Half depth contributes 64.
    data = bytes(value for y in range(8) for x in range(8)
                 for value in (x + 21 + 11, y + 33 + 7, 64 + 1, 255))
    expected = hashlib.sha256(data).hexdigest()
    for mode in ("control", "prism", "relay"):
        log = e.inspect(e.ROOT / f"Inputs-{mode}.ir.json")
        queue = int(mode != "control")
        image, counters = e.role(log, queue, queue, queue, queue)
        if image != f"output 0 256 {expected}" or not counters.endswith(" 64 11 1 11"):
            raise AssertionError((mode, image, counters, expected))
        if f"dispatches={2-queue} " not in log or "draws=2 " not in log:
            raise AssertionError((mode, "missing conversion or resolve"))
    print("MSAA, nonzero mip, cube, volume, depth: 64 exact pixels and counters on three paths", flush=True)


def opaque(plan):
    manifest = e.ROOT / "filters/relay/pass.json"
    spec = json.loads(manifest.read_bytes())
    try:
        for requirements in (["OPAQUE_WIN32_MEMORY"], ["D3D12_RESOURCE", "OPAQUE_WIN32_TIMELINE"],
                             [*spec["requires"], "D3D12_FENCE", "D3D12_RESOURCE"]):
            e.write(manifest, dict(spec, requires=requirements))
            message = "Missing external memory or fence declaration"
            e.run(*e.BUILD, "--verify", plan, reject=message)
            e.run(e.EXE, "--check", plan, reject=message)
        e.write(manifest, dict(spec, requires=["D3D12_RESOURCE", "D3D12_FENCE"]))
        e.run(e.EXE, plan, "--validate", reject="synchronization type differs from manifest")
    finally:
        e.write(manifest, spec)
    for code, reason in enumerate(("opaque device, driver", "Opaque allocation type or size",
                                   "Opaque allocation type or size", "Aliased or invalid cross-queue"), 1):
        graph = json.loads(plan.read_bytes())
        step = next(s for s in graph["steps"] if s["op"] == "external")
        step["config"][2] = code
        invalid = e.ROOT / f"opaque-{code}.ir.json"
        e.write(invalid, graph)
        e.run(e.EXE, invalid, "--validate", reject=reason)
    e.moved(Path(e.EXE), plan, e.ROOT / "Control.ir.json")


def check(plan):
    manifest = e.ROOT / "filters/prism/pass.json"
    spec = json.loads(manifest.read_bytes())
    print("adapter", e.sha(ADAPTER), "host", e.sha(TEST), "plan", e.sha(plan), flush=True)
    e.write(manifest, dict(spec, requires=["D3D12_RESOURCE"]))
    e.run(*e.BUILD, "--verify", plan, reject="Missing external memory or fence declaration")
    e.run(e.EXE, "--check", plan, reject="Missing external memory or fence declaration")
    e.write(manifest, spec)
    reject_queue_images(e.ROOT / "Mono.ir.json")
    invalid = e.ROOT / "Mismatch.ir.json"
    data = json.loads(plan.read_bytes())
    step = next(s for s in data["steps"] if s["op"] == "external")
    step["extension"]["execution"] = "host"
    e.write(invalid, data)
    e.run(*e.BUILD, "--verify", invalid, reject="Mismatched execution mode")
    e.run(e.EXE, "--check", invalid, reject="mismatched execution mode")
    step["extension"]["execution"] = "external"
    step["batchWidth"] = 1
    e.write(invalid, data)
    e.run(*e.BUILD, "--verify", invalid, reject="resource spans independent queue batches")
    e.run(e.EXE, "--check", invalid, reject="resource spans independent queue batches")
    os.environ["STUDIO_D3D12_TIMESTAMPS"] = "1"
    os.environ["STUDIO_RELAY_TIMESTAMPS"] = "1"
    # The plugin creates a separate VkInstance. Validate that instance too.
    os.environ["VK_INSTANCE_LAYERS"] = "VK_LAYER_KHRONOS_validation"
    for mode in ("prism", "relay"):
        print(e.run(e.EXE, e.ROOT / f"Clock-{mode}.ir.json", "--validate", "--queue-clock"), flush=True)
    converted_inputs()
    opaque(e.ROOT / "Relay.ir.json")
    print(e.run(TEST, e.ROOT, "--validate"), flush=True)
    report = e.inspect(plan)
    assert "vulkanSubmissions=2 externalSubmissions=1 queueWaits=1" in report
    assert e.role(report, 1, 1, 1, 2) == e.role(e.inspect(e.ROOT / "Control.ir.json"), 0, 0, 0, 0)


if __name__ == "__main__":
    check(plans())
    print("Vulkan / D3D12 queue handoff passed", flush=True)
