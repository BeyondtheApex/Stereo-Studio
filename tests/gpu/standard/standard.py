"""Build the public standard templates and compare their Vulkan output with independent geometry."""
import copy
import json
import os
from pathlib import Path
import subprocess
import sys

CASES = Path(__file__).resolve().parent
ENGINE = CASES.parents[2]
NODE, ADMIT, EXECUTE, DEST = sys.argv[1:]
OUT = Path(DEST).resolve()
OUT.mkdir(parents=True, exist_ok=True)
SDK = str(Path(os.environ["VULKAN_SDK"]) / "Bin")
os.environ["PATH"] = SDK + os.pathsep + os.environ["PATH"]
os.environ["VK_ADD_LAYER_PATH"] = SDK
BUILD = [NODE, ENGINE / "authoring/build.mjs", "--renderer"]


def run(*args, reject=False, reason=""):
    job = subprocess.run(args, cwd=OUT, text=True, encoding="utf8", errors="replace",
                         capture_output=True, timeout=90)
    if reject:
        if job.returncode != 1 or "Renderer:" not in job.stderr or reason not in job.stderr:
            raise AssertionError((args, job.returncode, job.stdout, job.stderr))
    elif job.returncode:
        raise AssertionError((args, job.returncode, job.stdout, job.stderr))
    else:
        print(job.stdout, end="", flush=True)


def build(name):
    dest = OUT / (name + ".ir.json")
    manifest = "deferred.json" if name == "Deferred" else "shaders.json"
    args = [*BUILD, CASES / (name + ".ts"), "--shaders", CASES / manifest, "--out", dest]
    run(*args)
    if name in ("Mixed", "Live", "Deferred"):
        run(*args, "--check")
        run(*BUILD, "--verify", dest)
    run(ADMIT, "--check", dest)
    return json.loads(dest.read_text(encoding="utf8"))


def declarations(file):
    data = json.loads(file.read_bytes())
    members = {item["entry"] for key, item in data.items() if key != "$include"}
    for child in data.get("$include", []):
        members.update(declarations(file.parent / child))
    return members


def continuation(plan):
    steps = plan["steps"]
    assert len(steps) == 12 and steps[-1]["fragment"]["entry"] == "probePanorama"
    by_name = {r["name"]: r for r in plan["resources"]}
    assert all(not key.endswith((".material", ".id")) for key in by_name)
    assert not any(key in by_name for prefix in ("opaque", "transparent")
                   for key in (prefix+".color", prefix+".depth", prefix+".normal", prefix+".motion"))
    surface, lighting, *tail = steps[4:-1]
    assert len(surface["colors"]) == 3 and lighting["fragment"]["entry"] == "resolveLighting"
    assert [len(p["colors"]) for p in tail] == [0, 0, 3, 3, 1]
    for p in tail:
        assert p["depth"]["load"] == "load" and p["depth"]["view"] == surface["depth"]["view"]
        assert all(c["load"] == "load" for c in p["colors"])
        if p["colors"]:
            assert p["colors"][0]["view"] == lighting["colors"][0]["view"]
        for i, target in enumerate(p["colors"][1:], start=1):
            assert target["view"] == surface["colors"][i]["view"]
    assert not tail[-1]["depth"]["write"] and tail[-1]["colors"][0]["blend"] == "alpha"
    for fault in ("color", "depth", "motion", "samples", "format", "alias"):
        damaged = copy.deepcopy(plan)
        draws = damaged["steps"]
        field = next(r for r in damaged["resources"] if r["name"] == "attributes.motion")
        reason = "uninitialized read"
        if fault == "color":
            draws[5]["colors"][0]["store"] = False
        elif fault == "depth":
            draws[4]["depth"]["store"] = False
        elif fault == "motion":
            draws[4]["colors"][2]["store"] = False
        elif fault == "samples":
            field["samples"] = 4
            reason = "mismatched attachment dimensions"
        elif fault == "format":
            field["format"] = "r32-uint"
            reason = "attachment type mismatch"
        else:
            draws[8]["colors"][2]["view"] = draws[8]["colors"][1]["view"]
            reason = "overlapping writes"
        bad = OUT / ("bad-continuation-"+fault+".ir.json")
        bad.write_text(json.dumps(damaged), encoding="utf8")
        run(ADMIT, "--check", bad, reject=True, reason=reason)
    print("Reused prior attachments. Rejected six damaged plans before GPU allocation.")


def main():
    mixed, live, a, b = map(build, ("Mixed", "Live", "ProducerA", "ProducerB"))
    deferred = build("Deferred")
    continuation(deferred)
    used = {op[kind]["entry"] for plan in (mixed, live, a, b, deferred) for op in plan["steps"]
            for kind in ("vertex", "fragment", "kernel") if kind in op}
    assert used == declarations(CASES / "deferred.json"), sorted(used)
    steps = mixed["steps"]
    assert len(steps) == 27 and len(live["steps"]) == 5
    for i in range(8):
        group = [steps[i + n] for n in (0, 8, 16)]
        assert len({p["vertex"]["module"] for p in group}) == 1
        assert len({p["firstInstance"] for p in group}) == 1
        assert len({p["instances"] for p in group}) == 1
        assert [len(p["colors"]) for p in group] == [0, 0, 5]
    assert steps[0]["instances"] == 4
    assert steps[24]["instances"] == 2 and len(steps[24]["colors"]) == 1
    assert "views" not in {arg["name"] for arg in steps[16]["fragment"]["args"]}
    assert "views" in {arg["name"] for arg in steps[17]["fragment"]["args"]}
    assert not any(o["readback"] for doc in (a, b) for o in doc["outputs"])
    assert [s["target"]["count"] for s in b["steps"]] == [64, 64, 1]
    assert [len(s["colors"]) for s in live["steps"][1:]] == [2, 2, 1, 1]
    # A float target cannot silently replace the uint object channel.
    identifier = next(r for r in mixed["resources"] if r["name"] == "eye.id")
    identifier["format"] = "rgba16-float"
    damaged = OUT / "bad-identifier.ir.json"
    damaged.write_text(json.dumps(mixed), encoding="utf8")
    run(ADMIT, "--check", damaged, reject=True)
    print(f"All {len(used)} declared entries, material contracts and object ID rejection passed")
    run(EXECUTE, OUT)


if __name__ == "__main__":
    main()
