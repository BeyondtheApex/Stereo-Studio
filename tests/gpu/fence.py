"""Distinguish one validation-layer label error from unsafe writes."""
import os
from pathlib import Path
import re
import subprocess
import sys


def run(executable, mode):
    result = subprocess.run([executable, mode], capture_output=True, text=True, errors="replace",
                            env=dict(os.environ, VK_LAYER_VALIDATE_SYNC="1"), timeout=30)
    log = result.stdout + result.stderr
    layer = re.search(r"validation_layer=(\S+) implementation=(\d+)", log)
    if not layer:
        raise RuntimeError(log)
    return result.returncode, layer.groups(), log


def deferred_fill(log):
    # Only the deferred, already-fenced batch on this exact layer. The second
    # fill is recorded on a different command buffer on the same queue.
    pair = re.search(
        r"\[Vulkan\] vkQueueSubmit2\(\): WRITE_AFTER_WRITE hazard detected\. "
        r"vkCmdFillBuffer \(from VkCommandBuffer (0x[0-9a-fA-F]+) submitted on the current "
        r"VkQueue (0x[0-9a-fA-F]+)\) writes to VkBuffer 0x[0-9a-fA-F]+, which was previously "
        r"written by another vkCmdFillBuffer command \(from VkCommandBuffer (0x[0-9a-fA-F]+) "
        r"submitted on VkQueue \2\)\.", " ".join(log.split()))
    return (pair is not None and pair[1] != pair[3] and log.count("[Vulkan]") == 1
            and log.count("vkCmdFillBuffer") == 2 and "VK_ACCESS_2_TRANSFER_WRITE_BIT" in log
            and "VK_PIPELINE_STAGE_2_CLEAR_BIT" in log)


def check(executable, mode):
    code, layer, log = run(executable, mode)
    summary = re.search(rf"signal={mode} retired=1 verified=16 errors=(\d+) warnings=0", log)
    if not summary:
        raise RuntimeError(log)
    count = int(summary[1])
    if not count and code == 0 and "[Vulkan]" not in log:
        return layer, False
    if not (mode == "after" and layer == ("1.4.350", "1") and count == code == 1 and deferred_fill(log)):
        raise RuntimeError(log)
    print(log)
    return layer, True


if __name__ == "__main__":
    player = Path(sys.argv[1]).resolve()
    control, _ = check(player, "before")
    observed, reproduced = check(player, "after")
    code, layer, log = run(player, "conflict")
    if not (code == 1 and "conflict submitted=0 errors=1 warnings=0" in log
            and "WRITE_AFTER_WRITE" in log and "vkCmdFillBuffer" in log
            and log.count("[Vulkan]") == 1 and not deferred_fill(log)):
        raise RuntimeError(log)
    if control != observed or control != layer:
        raise RuntimeError("Different validation layers")
    print(f"VVL {control} before_errors=0 deferred_fence_diagnostic={int(reproduced)} "
          "verified_bytes=32 real_waw_rejected=1 invalid_submissions=0")
