"""Run the published zero image, independent histories and trace/raster mix."""
import json
import os
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
NODE, EXE, DEST = sys.argv[1:]
OUT = Path(DEST).resolve()
OUT.mkdir(parents=True, exist_ok=True)
os.environ["PATH"] = str(Path(os.environ["VULKAN_SDK"]) / "Bin") + os.pathsep + os.environ["PATH"]
os.environ["VK_ADD_LAYER_PATH"] = str(Path(os.environ["VULKAN_SDK"]) / "Bin")
build = [NODE, ROOT / "authoring/build.mjs", "--renderer"]
for source in ("Seed", "Raster", "Hybrid", "RasterFlat", "HybridFlat"):
    dest = OUT / (source + ".ir.json")
    args = [*build, HERE / (source + ".ts"), "--shaders", HERE / "shaders.json", "--out", dest]
    for cmd in (args, [*args, "--check"], [*build, "--verify", dest]):
        subprocess.run(cmd, check=True, cwd=OUT, timeout=45)
for suffix in ("", "Flat"):
    fallback = json.loads((OUT / ("Raster" + suffix + ".ir.json")).read_bytes())
    if len(fallback["steps"]) != 1 or fallback["steps"][0]["op"] != "graphics":
        raise ValueError("Unexpected raster work")
    for unit in json.loads((OUT / ("Hybrid" + suffix + ".ir.json")).read_bytes())["pipelines"]:
        graph = unit["graph"]
        if (graph["resources"][:len(fallback["resources"])] != fallback["resources"] or
                graph["steps"][0] != fallback["steps"][0]):
            raise ValueError("Changed raster inputs or draw command")
        build, = [s for s in graph["steps"] if s["op"] == "build"]
        if ([(i["id"], i["mask"]) for i in build["instances"]] != [(911, 1), (37, 2)] or
                len(build["meshes"]) != 1 or any(i["mesh"] != 0 for i in build["instances"]) or
                build["meshes"][0]["stream"]["first"] != 192 or build["meshes"][0]["stream"]["count"] != 384):
            raise ValueError("Wrong instance or geometry mapping")
sys.exit(subprocess.run([EXE, OUT], cwd=OUT, timeout=45).returncode)
