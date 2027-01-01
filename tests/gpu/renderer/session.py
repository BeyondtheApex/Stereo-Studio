"""Session graph admission on both sides and real Vulkan clocked execution."""
from pathlib import Path
import copy
import json
import os
import subprocess
import sys

src = Path(__file__).resolve().parent
root = src.parents[2]
node, exe, dest = sys.argv[1:]
folder = Path(dest).resolve()
folder.mkdir(parents=True, exist_ok=True)
os.environ['VK_ADD_LAYER_PATH'] = str(Path(os.environ["VULKAN_SDK"]) / "Bin")
build = [node, root / "authoring/build.mjs", "--renderer"]


def run(*args, reject=None):
    result = subprocess.run(args, cwd=folder, capture_output=True, text=True, encoding="utf8", errors="replace", timeout=90)
    if reject is not None:
        if result.returncode != 1 or reject not in result.stderr:
            raise AssertionError((args, result.returncode, result.stderr, result.stdout))
    elif result.returncode:
        raise AssertionError((args, result.returncode, result.stderr, result.stdout))
    else:
        print(result.stdout, end="")
        print(result.stderr, end="", file=sys.stderr)


for name in ["Session", "Produce"]:
    doc = folder / (name + ".ir.json")
    run(*build, src / (name + '.ts'), "--shaders", src / 'shaders.json', '--out', doc)
session = folder / "Session.ir.json"
run(*build, "--verify", session)
run(exe, "--check", session)
original = json.loads(session.read_text(encoding='utf8'))
for name in ("session", "nested-graph"):
    for version in (1, original["version"] + 1):
        candidate = copy.deepcopy(original)
        unit = candidate if name == "session" else candidate["pipelines"][0]["graph"]
        unit["version"] = version
        trial = folder / f"wrong-version-{name}-{version}.json"
        trial.write_text(json.dumps(candidate), encoding="utf8")
        run(exe, "--check", trial, reject="version")
        run(*build, "--verify", trial, reject="version")
cases = [
    ("cycle", "1.links.0", dict(input="image", producer="overlay", output="color", selection="current"), "overlay -> display -> overlay"),
    ("frequency", "2.frequencyHz", -15, ""),
    ("clock", "1.links.0", dict(input="image", producer="camera", output="screen", selection="current"), "incompatible clocks"),
    ("previous", "3.links.0", dict(input="image", producer="echo", output="color", selection="previous"), "missing initial"),
    ("latest", "1.links.0", dict(input="image", producer="camera", output="screen", selection="latest"), "maximum age"),
    ("format", "0.graph.resources.0.semantic", "display", "incompatible view"),
    ("readback", "0.links.0.output", "cpu", ""),
    ("missing", "0.links.0.input", "xxx", ""),
    ("name", "1.name", "overlay", "Duplicate pipeline"),
    ("budget", "4.budgetUs", 0, ""),
    ("repeat", "0.links", original['pipelines'][0]['links'] * 2, ""),
    ("event", "1.event", "bad", "invalid event"),
    ("slots", "0.slots", 1, ""),
    ("host", "1.finalReadback", True, "finalReadback requires progressive")
]
for i, (name, path, value, message) in enumerate(cases):
    candidate = copy.deepcopy(original)
    fields = [int(k) if k.isdecimal() else k for k in path.split('.')]
    target = candidate["pipelines"]
    for k in fields[:-1]:
        target = target[k]
    target[fields[-1]] = value
    trial = folder / (name + ".json")
    trial.write_text(json.dumps(candidate), encoding='utf8')
    run(exe, "--check", trial, reject=message or "Session:")
    if i in [0, 2, 3, 4, 5, 10, 11, 13]:
        run(*build, "--verify", trial, reject=message)
reverse = copy.deepcopy(original)
reverse["pipelines"].reverse()
(folder / "reverse.json").write_text(json.dumps(reverse), encoding='utf8')
original["pipelines"][3]["slots"] = 4
(folder / "changed.json").write_text(json.dumps(original), encoding='utf8')
print(f"native rejection cases={len(cases)} offline=8")
run(exe, folder)
