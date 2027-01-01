"""Run with a fixed host. Typecheck and bake in a project with no native DLLs."""
from __future__ import annotations

import copy
import re
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from fixtures import package, sha, write
from portable_pass import moved

CASES = Path(__file__).resolve().parent
ENGINE = CASES.parents[3]
NODE, EXE, DEST, SINGLE, PAIR, COMMON, REPLACEMENT = sys.argv[1:]
LIBS = {"pigment": Path(SINGLE), "duet": Path(PAIR), "common": Path(COMMON)}
BUILD = [NODE, ENGINE / "authoring/build.mjs", "--renderer"]
SDK = str(Path(os.environ["VULKAN_SDK"]) / "Bin")
os.environ["PATH"] = SDK + os.pathsep + os.environ["PATH"]
os.environ["VK_ADD_LAYER_PATH"] = SDK
OUT = Path(DEST).resolve()
OUT.mkdir(parents=True, exist_ok=True)
ROOT = Path(tempfile.mkdtemp(dir=OUT, prefix="package-"))
print("project", ROOT, flush=True)


def run(*args, reject=None):
    p = subprocess.run(args, cwd=OUT, capture_output=True, text=True, encoding="utf8", errors="replace", timeout=90)
    for stream in (p.stdout, p.stderr):
        if "Validation Error" in stream:
            start = stream.index("Validation Error")
            raise AssertionError((args, stream[start:start+1500]))
    if reject is None:
        if p.returncode:
            raise AssertionError((args, p.returncode, p.stdout[-2000:], p.stderr[-3000:]))
    else:
        if p.returncode != 1 or reject not in p.stderr + p.stdout:
            raise AssertionError((args, reject, p.returncode, p.stdout[-700:], p.stderr[-1400:]))
        print("rejected", reject, flush=True)
    return p.stdout


def offline():
    for file in ("Program.ts", "Clock.ts", "Interface.ts", "Filter.slang", "Scene.slang", "shaders.json"):
        shutil.copyfile(CASES / file, ROOT / file)
    (ROOT / "filters").mkdir()
    shutil.copyfile(CASES / "filters/index.ts", ROOT / "filters/index.ts")
    for name, binary in LIBS.items():
        package(ROOT, name, binary)
    assert not list(ROOT.rglob("*.dll"))
    print(run(*BUILD, ROOT / "Interface.ts", "--project-root", ROOT, "--types-only"), flush=True)


def bake(name, stages, layers=2, entry="Program", **kw):
    settings = dict(stages=stages, layers=layers, **kw)
    (ROOT / "settings.ts").write_text("export const settings=" + json.dumps(settings) + " as const\n")
    out = ROOT / (name + ".ir.json")
    report = run(*BUILD, ROOT / (entry + ".ts"), "--project-root", ROOT, "--shaders", ROOT / "shaders.json", "--out", out)
    print("baked", name, sha(out), report.splitlines()[-1:], flush=True)
    return out


def install(name, binary=None):
    path = ROOT / "filters" / name / (name + ".dll")
    shutil.copyfile(binary or LIBS[name], path)
    return path


def inspect(plan):
    result = run(EXE, plan, "--validate")
    print(plan.name, result, flush=True)
    return result


def programs():
    offline()
    graphs = {}
    for name, stages in (("Off", []), ("Single", ["pigment"]), ("Control", ["control"]), ("Pair", ["duet"]),
                         ("Shared", ["common"]), ("Chain", ["pigment", "duet"]),
                         ("Double", ["control", "control"]), ("Reuse", ["pigment", "pigment"])):
        graphs[name] = bake(name, stages)
    graphs["Mono"] = bake("Mono", ["pigment"], 1)
    graphs["Four"] = bake("Four", ["duet"], 4)
    graphs["Reverse"] = bake("Reverse", ["pigment"], reverse=True)
    graphs["Cut"] = bake("Cut", ["pigment"], interrupt={"sequence": 2, "eye": 2})
    graphs["PairReverse"] = bake("PairReverse", ["duet"], reverse=True)
    graphs["Split"] = bake("Split", ["duet"], batchWidth=1)
    graphs["Clock"] = bake("Clock", ["pigment"], entry="Clock")
    assert not list(ROOT.rglob("*.dll"))
    return graphs


def wrappers(programs):
    for name, path in programs.items():
        if name == "Clock":
            continue
        graph = json.loads(path.read_bytes())
        wrapper = dict(format="studio-render-session", version=graph["version"], pipelines=[
            dict(name="view", trigger="display", graph=graph, slots=3, links=[])])
        write(ROOT / (name + ".session.ir.json"), wrapper)
    sub = ROOT / "new"
    sub.mkdir()
    shutil.copyfile(REPLACEMENT, sub / "pigment.dll")
    package(ROOT, "pigment", Path(REPLACEMENT), "v2")
    (ROOT / "filters/pigment/pass.json").replace(sub / "pass.json")
    package(ROOT, "pigment", LIBS["pigment"])


def malformed(plan):
    # Each hostile document goes through both offline and native admission.
    # In particular, an output that aliases a different eye's input cannot
    # depend on execution order inside a native batch.
    original = json.loads(plan.read_bytes())
    bad = ROOT / "Invalid.ir.json"

    def expect(label, change, ts, native=None):
        doc = copy.deepcopy(original)
        step = next(s for s in doc["steps"] if s["op"] == "external")
        change(step, *step["bindings"])
        write(bad, doc)
        print(label, flush=True)
        run(*BUILD, "--verify", bad, reject=ts)
        run(EXE, "--check", bad, reject=native or ts)

    expect("identity", lambda s, a, b: b.update(id=a["id"]), "repeated view id")
    expect("absent", lambda s, a, b: a.pop("id"), "missing or repeated view id")
    expect("width", lambda s, a, b: s.update(batchWidth=2), "invalid batch width")
    expect("multi mip", lambda s, a, b: a["ports"][0]["view"].update(levels=1), "invalid pass image shape")
    expect("port", lambda s, a, b: b["ports"].pop(), "missing view ports")
    expect("signature", lambda s, a, b: b["ports"][0].update(name="wrong"), "port signature")
    expect("duplicate", lambda s, a, b: b["ports"][2].update(view=a["ports"][2]["view"]),
           "overlapping", "overlapping")
    expect("alias", lambda s, a, b: b["ports"][2].update(view=a["ports"][0]["view"]),
           "overlapping", "overlapping")
    expect("bounds", lambda s, a, b: b["ports"][2]["view"].update(first=2), "port range")
    expect("rectangle", lambda s, a, b: a["ports"][0].update(rect=dict(x=31, y=0, width=2, height=1)),
           "invalid rectangle")
    expect("partial", lambda s, a, b: b["ports"][2].update(rect=dict(x=0, y=0, width=1, height=1)),
           "invalid rectangle")
    expect("view contract", lambda s, a, b: s["extension"]["views"].update(history=False),
           "Mismatched module views", "manifest name or view contract mismatch")
    expect("port contract", lambda s, a, b: s["extension"].update(contract=18), "port contract", "contract")
    expect("configuration", lambda s, a, b: s["extension"].update(configVersion=3),
           "configuration version", "config")
    for change, reason in ((dict(budgetBytes=1), "budget exceeded"),
                           (dict(config=[99, 0, 0]), "prepare failed")):
        doc = copy.deepcopy(original)
        next(s for s in doc["steps"] if s["op"] == "external").update(change)
        write(bad, doc)
        run(EXE, bad, "--validate", reject=reason)


def role(report, libraries, instances, calls, dispatches):
    fields = {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", report)}
    expected = dict(libraries=libraries, instances=instances, calls=calls, submitted=calls, passCopies=0,
                    copies=0, passDispatches=dispatches, submissions=1)
    for key, value in expected.items():
        assert fields[key] == value, (key, value, report)
    return [line for line in report.splitlines() if line.startswith("output ")]


def binary_cases(graphs):
    single, control = graphs["Single"], graphs["Control"]
    fingerprint = sha(Path(EXE))
    print("fixed host", EXE, fingerprint, flush=True)
    assert not list(ROOT.rglob("*.dll"))
    role(inspect(graphs["Off"]), 0, 0, 0, 0)
    expected = role(inspect(control), 0, 0, 0, 0)
    double = role(inspect(graphs["Double"]), 0, 0, 0, 0)
    assert len(expected) == len(double) == 4
    run(EXE, single, "--validate", reject="pigment")
    # Right manifest, wrong library. Recompute its digest to force the
    # independent C table check, not just a checksum failure.
    install("pigment", LIBS["duet"])
    package(ROOT, "pigment", LIBS["duet"])
    run(EXE, single, "--validate", reject="native module name")
    package(ROOT, "pigment", LIBS["pigment"])
    install("pigment")
    manifest = ROOT / "filters/pigment/pass.json"
    metadata = json.loads(manifest.read_bytes())
    write(manifest, dict(metadata, requires=["unsupportedFeature"]))
    run(EXE, single, "--validate", reject="device capability not enabled")
    write(manifest, metadata)
    assert role(inspect(single), 1, 2, 2, 2) == expected
    assert role(inspect(graphs["Reuse"]), 1, 4, 4, 4) == double
    moved(Path(EXE), single, control)
    install("duet")
    assert role(inspect(graphs["Pair"]), 1, 1, 1, 2) == expected
    assert role(inspect(graphs["Split"]), 1, 2, 2, 2) == expected
    assert role(inspect(graphs["Reverse"]), 1, 2, 2, 2) == expected
    assert role(inspect(graphs["PairReverse"]), 1, 1, 1, 2) == expected
    assert role(inspect(graphs["Chain"]), 2, 3, 3, 4) == double
    assert len(role(inspect(graphs["Four"]), 1, 2, 2, 4)) == 8
    assert role(inspect(graphs["Mono"]), 1, 1, 1, 1) == expected[:2]
    install("common")
    shared = role(inspect(graphs["Shared"]), 1, 1, 1, 1)
    assert shared[:2] == expected[:2] and shared[2].split()[2:] == expected[0].split()[2:]
    wrappers(graphs)
    run(*BUILD, "--verify", graphs["Clock"])
    run(*BUILD, "--verify", ROOT / "Single.session.ir.json")
    print(run(EXE, ROOT, "--validate"), flush=True)
    assert sha(Path(EXE)) == fingerprint


def main():
    graphs = programs()
    binary_cases(graphs)
    malformed(graphs["Single"])
    print("external passes and view clocks passed", flush=True)


if __name__ == "__main__":
    main()
