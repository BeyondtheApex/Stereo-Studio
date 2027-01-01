"""Check the clocked Renderer session against independent Vulkan call records."""
import argparse
from collections import Counter
import json
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests" / "physics"))
sys.path.insert(0, str(ROOT / "tools"))
from trace_allocations import compact_environment, compact_events
from workloads import require, sha


def inputs(exe, plans):
    files = [p for p in plans.rglob("*") if p.is_file()]
    require(any(p.name == "clock.json" for p in files) and any(p.suffix == ".spv" for p in files),
            "Run studio.renderer.session to stage the plans first")
    return dict(binary=sha(exe), plans={p.relative_to(plans).as_posix(): sha(p) for p in sorted(files)})


def audit(lines, log):
    for marker in ("display=90 fixed=15 echo=90 overlay=90 event=3 exact=1 progressive=3",
                   "duplicates=1 occupied=1 deferred=3 cancel=1 expired=6 reorder=1 reset=1",
                   "stage=1 rollback=8 cancelled=1 old_reader=1 stale_after_swap=2",
                   "pins=3 busy=1 resume=1 replacement=1",
                   "grow=3 shrink=3 rejected=1 cancelled=1 blocked_reuse=0 read_after_retire=2"):
        require(log.count(marker) == 1, "Missing or duplicated clock/replacement phase " + marker)
    calls = Counter()
    idle = False
    for _, _, name, event in compact_events(lines):
        if name in ("vkQueueWaitIdle", "vkDeviceWaitIdle"):
            idle = True
        if name in ("vkQueueSubmit", "vkQueueSubmit2"):
            require(not idle, "Queue or device idle wait before the last submission")
        if name.startswith(("vkCreate", "vkAllocate", "vkQueue", "vkDeviceWait", "vkResetCommand",
                            "vkBeginCommand", "vkEndCommand")):
            require("VK_SUCCESS" in event, "Unsuccessful Vulkan call " + event)
        calls[name] += 1
    for kind in ("Instance", "Device", "CommandPool", "Semaphore", "Fence", "Buffer", "Image",
                 "ImageView", "DescriptorSetLayout", "DescriptorPool", "PipelineLayout", "ShaderModule"):
        require(calls["vkCreate" + kind] == calls["vkDestroy" + kind] > 0, "Unbalanced " + kind)
    require(calls["vkAllocateMemory"] == calls["vkFreeMemory"] > 0, "Unbalanced device memory")
    require(calls["vkCreateGraphicsPipelines"] + calls["vkCreateComputePipelines"] ==
            calls["vkDestroyPipeline"] > 0, "Unbalanced pipelines")
    require(calls["vkBeginCommandBuffer"] == calls["vkEndCommandBuffer"] ==
            calls["vkResetCommandPool"] == calls["vkQueueSubmit2"] == 397,
            "Changed submission count or missing command-pool reset")
    # A command set per in-flight slot, plus the device's utility pool.
    # The test grows and shrinks a three-slot ring and holds one old queue.
    require(calls["vkCreateCommandPool"] == calls["vkAllocateCommandBuffers"] + 1 <= 135,
            "Unexpected command-pool growth on replacement")
    require(calls["vkCmdPipelineBarrier2"] > calls["vkQueueSubmit2"] and
            calls["vkDeviceWaitIdle"] == calls["vkQueueWaitIdle"] == 1,
            "Missing transitions or unexpected idle wait")
    return dict(sorted(calls.items()))


def verify(out):
    text = (out / "run.log").read_text(encoding="utf8", errors="replace")
    with (out / "api.txt").open(encoding="utf8", errors="replace") as stream:
        calls = audit(stream, text)
    rows = {k: sha(out / k) for k in ("run.log", "api.txt", "layer.json", "inputs.json")}
    return dict(hashes=rows, calls=calls)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--replay", action="store_true")
    args = parser.parse_args()
    output = args.out.resolve()
    proof = output / "audit.json"
    require(bool(args.build) != args.replay, "Provide a build or replay an existing recording")
    if not args.replay:
        build = args.build.resolve()
        exe, plans = build / "bin" / "studio_render_session.exe", build / "session-plans"
        recorded = inputs(exe, plans)
        output.mkdir(exist_ok=False, parents=True)
        env = compact_environment(output, dict(os.environ, VK_LAYER_VALIDATE_SYNC="1"))
        with (output / "run.log").open("wb") as log:
            subprocess.run([exe, plans], stdout=log, stderr=subprocess.STDOUT, env=env, check=True, timeout=90)
        require(inputs(exe, plans) == recorded, "Session inputs changed during capture")
        (output / "inputs.json").write_text(json.dumps(recorded, indent=2) + "\n", encoding="utf8")
        proof.write_text(json.dumps(verify(output), indent=2) + "\n", encoding="utf8")
    result = verify(output)
    require(result == json.loads(proof.read_bytes()), "Session trace changed")
    calls = result["calls"]
    print({k: calls[k] for k in ("vkCreateCommandPool", "vkDestroyCommandPool", "vkQueueSubmit2",
                                 "vkCmdPipelineBarrier2", "vkQueueWaitIdle", "vkDeviceWaitIdle")})


if __name__ == "__main__":
    main()
