"""Build a shared output package and exercise the real Vulkan destination."""
from pathlib import Path
import os
import subprocess
import sys

node, exe, folder, *options = sys.argv[1:]
src = Path(__file__).resolve().parent
out = Path(folder).resolve()
out.mkdir(parents=True, exist_ok=True)
case = options.pop(0) if options[:1] == ['Coverage'] else 'Surface'
package = out / (case+".ir.json")
build = src.parents[2] / "authoring/build.mjs"
os.environ["VK_ADD_LAYER_PATH"] = str(Path(os.environ["VULKAN_SDK"]) / "Bin")
subprocess.run([node, build, "--renderer", src / (case+".ts"), "--shaders", src / (case.lower()+".json"),
                "--out", package], check=True, cwd=out, timeout=80)
subprocess.run([exe, package, *options], check=True, cwd=out, timeout=90)
