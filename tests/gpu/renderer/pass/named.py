"""Install one real DLL with both recording and queue entry points."""
from copy import deepcopy
import json
from pathlib import Path
import shutil
import sys

SUITE = Path(sys.argv.pop())
import external as e
from portable_pass import kit

MANIFEST = "filters/suite/pass.json"
FILE = e.ROOT / MANIFEST
DLL = FILE.with_name("suite.dll")


def reject(plan, doc, why):
    e.write(FILE, doc)
    e.run(*e.BUILD, "--verify", plan, reject=why)
    e.run(e.EXE, "--check", plan, reject=why)
    try:
        kit.passes(json.loads(plan.read_bytes()), e.ROOT)
    except ValueError as error:
        assert why.lower() in str(error).lower(), error
    else:
        raise AssertionError("Packaging accepted " + why)


def invalid(plan, doc):
    members = doc["passes"]
    reject(plan, dict(doc, passes=[]), "nonempty render pass list")
    reject(plan, dict(doc, passes=members + [members[0]]), "Duplicate render pass")
    reject(plan, dict(doc, passes=members[1:]), "Unknown render pass pigment")
    reject(plan, dict(doc, passes=members + [dict(members[0], name="extra", library={})]), "Invalid pass fields")
    mismatch = deepcopy(doc)
    mismatch["passes"][2]["configVersion"] = 2
    reject(plan, mismatch, "configuration version")
    # A v1 symbol has a different function signature, even for a matching DLL.
    wrong = deepcopy(doc)
    wrong["passes"][3]["entry"] = "studioSubmitPass"
    reject(plan, wrong, "entry or ABI")
    # Each layer agrees on a valid reference, but the actual DLL does not.
    for index, name, reason in ((0, "missing", "incompatible recording ABI"),
                                (3, "missing", "incompatible queue ABI"),
                                (2, "duet", "native module name")):
        graph, changed = json.loads(plan.read_bytes()), deepcopy(doc)
        member = changed["passes"][index]
        original = member["name"]
        member.update(name=name, contract=99)
        for step in graph["steps"]:
            if step["op"] == "external" and step["extension"]["name"] == original:
                step["extension"].update(name=name, contract=99)
        candidate = e.ROOT / "unknown.ir.json"
        e.write(candidate, graph)
        e.write(FILE, changed)
        e.run(e.EXE, "--check", candidate)
        e.run(e.EXE, candidate, "--validate", reject=reason)
    e.write(FILE, doc)


def main():
    e.offline()
    doc = e.package(e.ROOT, "suite", SUITE)
    stages = ["pigment", "relay", "duet", "echo", "pigment"]
    mixed = e.bake("Mixed", stages, suite=True)
    control = e.bake("Control", ["control"] * len(stages))
    singles = {name: e.bake(name, [name], suite=True) for name in ("pigment", "glaze")}
    e.write(FILE.with_name("subset.json"), dict(doc, passes=doc["passes"][:1]))
    subset = json.loads(singles["pigment"].read_bytes())
    next(s for s in subset["steps"] if s["op"] == "external")["extension"]["manifest"] = "filters/suite/subset.json"
    singles["subset"] = e.ROOT / "subset.ir.json"
    e.write(singles["subset"], subset)
    assert not list(e.ROOT.rglob("*.dll"))
    e.run(*e.BUILD, "--verify", mixed)
    e.run(e.EXE, "--check", mixed)
    old = e.LIBS["pigment"]
    shutil.copyfile(old, DLL)
    e.write(FILE, dict(doc, library=dict(file=DLL.name, sha256=e.sha(old))))
    e.run(e.EXE, singles["pigment"], "--validate", reject="Missing local studioRenderPassByName")
    e.write(FILE, doc)
    shutil.copyfile(SUITE, DLL)
    result = e.inspect(mixed)
    assert "externalSubmissions=2 queueWaits=2" in result
    assert e.role(result, 1, 7, 7, 10) == e.role(e.inspect(control), 0, 0, 0, 0)
    proof = e.moved(Path(e.EXE), mixed, control)
    record = proof["selected"]["passes"][MANIFEST]
    assert record["names"] == sorted(set(stages)) and list(record["binaries"]) == [DLL.name]
    e.wrappers(singles)
    print(e.run(e.EXE, e.ROOT, "--validate", "--named"), flush=True)
    invalid(mixed, doc)
    # Device checks and native queries apply only to selected members.
    unused = deepcopy(doc)
    unused["passes"][1]["requires"] = ["futureDeviceFeature"]
    e.write(FILE, unused)
    e.inspect(mixed)
    e.run(e.EXE, singles["glaze"], "--validate", reject="device capability not enabled")
    e.write(FILE, doc)
    print("Named pass suite passed", flush=True)


if __name__ == "__main__":
    main()
