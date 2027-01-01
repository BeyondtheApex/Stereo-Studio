"""One consumer program and three independent sources. Artifacts stay in the build tree."""
import copy
import json
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
CASES = ROOT / "tests/gpu/renderer"
node, exe, output = sys.argv[1:]
folder = Path(output).resolve()
folder.mkdir(parents=True, exist_ok=True)
for name in ("Produce", "Consume", "World", "Variable"):
    args = ["--runtime", HERE / "World.ts"] if name == "World" else [
        "--renderer", (HERE if name == "Variable" else CASES) / (name + ".ts"), "--shaders", CASES / "shaders.json"]
    subprocess.run([node, ROOT / "authoring/build.mjs", *args, "--out", folder / (name + ".ir.json")],
                   cwd=folder, check=True, timeout=65)
world = json.loads((folder / "World.ir.json").read_text(encoding="utf8"))
for name, field, value in [
    ("owner", "owners", [0, 1, 4]), ("capacity", "capacity", 2), ("duplicate", "owners", [0, 2, 2]),
    ("width", "stride", 15), ("tooMany", "words", list(range(16))),
    ("invalidName", "name", "a/b"), ("invalidColumn", "capacity", 0),
    ("nestedName", "name", ["bad"]), ("negative", "owners", [0, 1, -1]),
    ("float", "words", [1.5] * 12), ("array", "words", [[]] * 12), ("unknown", "extra", 0)]:
    doc = copy.deepcopy(world)
    doc["columns"][0][field] = value
    (folder / (name + ".json")).write_text(json.dumps(doc), encoding="utf8")
(folder / "sameKey.json").write_text(json.dumps(world).replace('"owners":', '"owners":[],"owners":'), encoding="utf8")
subprocess.run([exe, folder], cwd=folder, check=True, timeout=40)
