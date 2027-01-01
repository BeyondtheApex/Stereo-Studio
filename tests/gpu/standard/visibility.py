"""Verify stable compaction, mixed index conventions and multiview safety."""
import json
import os
from pathlib import Path
import subprocess
import sys

CASES = Path(__file__).resolve().parent
ENGINE = CASES.parents[2]
NODE, ADMIT, EXE, DEST = sys.argv[1:]
OUT = Path(DEST).resolve()
OUT.mkdir(parents=True, exist_ok=True)
SDK = str(Path(os.environ["VULKAN_SDK"]) / "Bin")
os.environ["PATH"] = SDK + os.pathsep + os.environ["PATH"]
os.environ["VK_ADD_LAYER_PATH"] = SDK
BUILD = [NODE, ENGINE / "authoring/build.mjs", "--renderer"]


def run(*args):
    subprocess.run(args, cwd=OUT, check=True, timeout=90)


plan = OUT / "Visibility.ir.json"
args = [*BUILD, CASES / "Visibility.ts", "--shaders", CASES / "visibility.json", "--out", plan]
run(*args)
run(*args, "--check")
run(*BUILD, "--verify", plan)
run(ADMIT, "--check", plan)
doc = json.loads(plan.read_text(encoding="utf8"))
ops = doc["steps"]
draw = next(op for op in ops if op["name"] == "selected.surface.1")
assert draw["indirect"]["count"] == 16 and "indices" not in draw
draw = next(op for op in ops if op["name"] == "selected.surface.3")
assert draw["indirect"]["count"] == 20 and draw["vertices"] == 8 and draw["instances"] == 1
assert draw["indirect"] == next(op for op in ops if op["name"] == "selected.prepass.3")["indirect"]
assert draw["indirect"] != next(op for op in ops if op["name"] == "selected.shadow.3")["indirect"]
assert "indirect" not in next(op for op in ops if op["name"] == "mixed.surface.3")
assert "indirect" in next(op for op in ops if op["name"] == "mixed.surface.4")
assert sum(op["name"].endswith(".local") for op in ops if op["name"].startswith("mixed.")) == 5
assert sum(op["name"].endswith(".scan") for op in ops if op["name"].startswith("selected.")) == 9
for op in ops:
    if op["name"].endswith(".scan"):
        assert next(a["access"] for a in op["kernel"]["args"] if a["name"] == "blocks") == "update"
run(EXE, plan)
