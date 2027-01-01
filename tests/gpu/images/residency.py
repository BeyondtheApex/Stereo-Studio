"""Verify resident mip ranges, retired readers, and mixed-resolution host publications."""
from copy import deepcopy
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys

from formats import HERE, ROOT, digest, run


def reject_plans(node, admit, out, original):
    errors = {}
    broken = out / "bad.ir.json"
    for label, patch, subview in (
        ("single", dict(mips=1), {}),
        ("internal", dict(external=False), {}),
        ("nonzero", {}, dict(mip=2)),
        ("bounded", {}, dict(levels=3)),
    ):
        doc = deepcopy(original)
        doc["resources"][0].update(patch)
        next(a for a in doc["steps"][0]["kernel"]["args"] if a["name"] == "page")["view"].update(subview)
        broken.write_text(json.dumps(doc), encoding="utf8")
        errors[label] = [run(node, ROOT / "authoring/build.mjs", "--renderer", "--verify", broken,
                             out=out, reject=True), run(admit, "--check", broken, out=out, reject=True)]
    broken.unlink()
    return errors


def application(node, player, out, program, budget):
    for name, first in (("full", 0), ("tail", 3), ("tiny", 7)):
        (out / (name + ".pixels")).write_bytes(b"".join(
            bytes([i + 1]) * (4 * (128 >> i)**2) for i in range(first, 8)))
    binding = out / "mips.bindings.json"
    run(node, ROOT / "authoring/build.mjs", "--bindings", HERE / "ResidenceBindings.ts", "--out", binding, out=out)
    original = json.loads(binding.read_bytes())
    readings = out / "output"
    cmd = [player, "--program", program, "--bindings", binding, "--headless", "--validate",
           "--profile", "--frames", "12", "--fps", "90", "--readback", readings]
    log = run(*cmd, out=out)
    (out / "host.log").write_text(log, encoding="utf8")
    if (readings / "samples.bin").read_bytes() != struct.pack("<4I", 16, 16, 5, 1032):
        raise AssertionError("Wrong resident chain")
    stats = {k: int(v) for k, v in re.findall(r"image_(\w+)=(\d+)", log)}
    if ("Vulkan errors=0 warnings=0" not in log or "renderer frames=12 programs=1 submissions=12" not in log or
            not all(stats.get(k) == v for k, v in dict(ports=1, source_bytes=88748, publications=3, hits=9,
                submissions=3, uploaded_bytes=88748, deferred=0).items()) or not stats.get("reclaimed_bytes") or
            not (0 < stats["allocated_bytes"] < stats["resident_peak"] <= 4194304)):
        raise AssertionError(log[-1500:])
    errors = {}
    try:
        # Both individual resident pages fit. One byte below their sum
        # must still reject the promotion while the old reader is live.
        for name, diagnostic in (("budget", "resident budget"), ("overlap", "resident budget"),
                                  ("level", "resident mip"), ("truncated", "packed texture size")):
            doc = deepcopy(original)
            source = doc["images"][0]
            if name in ("budget", "overlap"):
                source["budgetBytes"] = 100 if name == "budget" else budget - 1
            else:
                source["samples"][0]["firstMip"] = 8 if name == "level" else 6
            binding.write_text(json.dumps(doc), encoding="utf8")
            # Budget checks use the selected device and run after loader diagnostics.
            rejected = subprocess.run(cmd, cwd=out, capture_output=True, timeout=30, text=True,
                                      encoding="utf8", errors="replace")
            if rejected.returncode != 1 or diagnostic not in rejected.stderr:
                raise AssertionError((name, rejected.returncode, rejected.stderr[-1500:]))
            errors[name] = next(line for line in rejected.stderr.splitlines() if diagnostic in line)
    finally:
        binding.write_text(json.dumps(original), encoding="utf8")
    return dict(stats=stats, rejected=errors, samples=digest(readings / "samples.bin"))


def check(node, admit, exe, dest, player=None):
    out = Path(dest).resolve()
    out.mkdir(exist_ok=True, parents=True)
    os.environ["VK_ADD_LAYER_PATH"] = str(Path(os.environ["VULKAN_SDK"]) / "Bin")
    plan = out / "Residence.ir.json"
    build = [node, ROOT / "authoring/build.mjs", "--renderer", HERE / "Residence.ts",
             "--shaders", HERE / "residence.json", "--out", plan]
    run(*build, out=out)
    run(*build, "--check", out=out)
    run(node, ROOT / "authoring/build.mjs", "--renderer", "--verify", plan, out=out)
    run(admit, "--check", plan, out=out)
    errors = reject_plans(node, admit, out, json.loads(plan.read_bytes()))
    log = run(exe, plan, out=out)
    (out / "verification.log").write_text(log, encoding="utf8")
    if "mips=8 first=0,3,0 bytes=176124" not in log:
        raise AssertionError(log[-1000:])
    report = dict(plan=digest(plan), executor=digest(Path(exe)), rejected=errors)
    print(log, end="")
    if player:
        budget = int(re.search(r"budget=(\d+)", log).group(1))
        report.update(player=digest(Path(player)), budget=budget,
                      host=application(node, player, out, plan, budget))
    (out / "verification.json").write_text(json.dumps(report, indent=2), encoding="utf8")


if __name__ == "__main__":
    check(*sys.argv[1:])
