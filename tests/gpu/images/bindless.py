"""Admit fixed and runtime texture tables, compare real material attachments and test old readers."""
from copy import deepcopy
import json
import os
from pathlib import Path
import re
import sys

from formats import HERE, ROOT, digest, run

STRATEGIES = ("direct", "small", "wide", "runtime", "partial", "variable", "late")


def tables(program):
    for step in program["steps"]:
        shaders = [step["kernel"]] if "kernel" in step else [step["vertex"], step["fragment"]]
        for shader in shaders:
            yield from (a for a in shader["args"] if "views" in a)


def store(out, name, doc):
    path = out / (name + ".ir.json")
    path.write_text(json.dumps(doc, separators=(",", ":")), encoding="utf8")
    return path


def variants(doc, out, admit):
    for name in STRATEGIES:
        plan = deepcopy(doc)
        plan["outputs"] = [v for v in doc["outputs"] if v["name"].startswith(name + ".")]
        if len(plan["outputs"]) != 11:
            raise AssertionError((name, plan["outputs"]))
        run(admit, "--check", store(out, name, plan), out=out)
    invalid = deepcopy(plan)
    instances = next(r for r in invalid["resources"] if r["name"] == "late.instances")["initial"]
    if len(instances) != 35 * 32:
        raise AssertionError("Standard instance layout changed")
    for word in range(28, len(instances), 32):
        instances[word] = 35  # First deliberately unbound slot, beyond the material records.
    invalid["outputs"] = [v for v in invalid["outputs"] if v["name"] == "late.pick.id"]
    if len(invalid["outputs"]) != 1:
        raise AssertionError("Missing identity output")
    run(admit, "--check", store(out, "invalid-index", invalid), out=out)
    for name in ("resized", "early"):
        other = deepcopy(plan)
        for a in tables(other):
            t = a.get("table")
            if t and t.get("updateAfterBind"):
                if name == "resized":
                    t["variable"] = 36
                else:
                    del t["updateAfterBind"]
        run(admit, "--check", store(out, name, other), out=out)


def controls(doc, command, admit, out):
    errors = {}

    def reject(name, modify, fixed=False):
        other = deepcopy(doc)
        arg = next(a for a in tables(other) if (("table" not in a) if fixed
                   else a.get("table", {}).get("updateAfterBind")))
        modify(arg)
        path = store(out, "invalid", other)
        errors[name] = [run(*command, "--verify", path, out=out, reject=True),
                        run(admit, "--check", path, out=out, reject=True)]
        path.unlink()

    reject("capacity", lambda a: a["table"].update(capacity=34))
    reject("allocation", lambda a: a["table"].update(variable=34))
    reject("overflow", lambda a: a["table"].update(variable=257))
    reject("uninitialized", lambda a: a["table"].update(partial=False))
    reject("zero", lambda a: a["table"].update(capacity=0))
    reject("missing views", lambda a: a.pop("views"))
    reject("undeclared runtime", lambda a: a.pop("table"))
    reject("fixed shader", lambda a: a.update(table={"capacity": len(a["views"])}), True)
    reject("short fixed", lambda a: a["views"].pop(), True)
    lower = json.loads((out / "Indices.ir.json").read_bytes())
    next(tables(lower))["table"]["variable"] = 5
    bad = store(out, "invalid", lower)
    errors["order"] = [run(*command, "--verify", bad, out=out, reject=True),
                       run(admit, "--check", bad, out=out, reject=True)]
    if not all("highest binding" in diagnostic for diagnostic in errors["order"]):
        raise AssertionError(errors["order"])
    bad.unlink()
    return errors


def application(player, out):
    results = []
    for name in ("direct", "late"):
        folder = out / ("read-" + name)
        log = run(player, "--program", out / (name + ".ir.json"), "--headless", "--validate", "--profile",
                  "--fps", "90", "--frames", "5", "--readback", folder, out=out)
        if "Vulkan errors=0 warnings=0" not in log or "renderer frames=5 programs=1 submissions=5" not in log:
            raise AssertionError(log[-1500:])
        (out / (name + ".log")).write_text(log, encoding="utf8")
        results.append({p.name.removeprefix(name + "."): digest(p) for p in folder.glob("*.bin")})
    if len(results[0]) != 11 or results[1] != results[0]:
        raise AssertionError(results)
    return results[0]


def inventory(out):
    paths = [out / (key + ".ir.json") for key in STRATEGIES]
    shaders = {shader["module"] + ".spv" for op in json.loads(paths[0].read_bytes())["steps"]
               for shader in (op["vertex"], op["fragment"])}
    paths.extend(out / ".studio/renderer" / name for name in sorted(shaders))
    return {p.relative_to(out).as_posix(): digest(p) for p in paths}


def verify(node, admit, exe, dest, player=None):
    out = Path(dest).resolve()
    out.mkdir(exist_ok=True, parents=True)
    os.environ["VK_ADD_LAYER_PATH"] = str(Path(os.environ["VULKAN_SDK"]) / "Bin")
    command = [node, ROOT / "authoring/build.mjs", "--renderer"]
    for name in ("Indices", "Bindless"):
        plan = out / (name + ".ir.json")
        build = [*command, HERE / (name + ".ts"), "--shaders", HERE / (name.lower() + ".json"), "--out", plan]
        run(*build, out=out)
        run(*build, "--check", out=out)
        run(*command, "--verify", plan, out=out)
        run(admit, "--check", plan, out=out)
    doc = json.loads(plan.read_bytes())
    variants(doc, out, admit)
    errors = controls(doc, command, admit, out)
    log = run(exe, out, out=out)
    print(log, end="")
    (out / "verification.log").write_text(log, encoding="utf8")
    cases = {r["verified"]: {k: int(v) for k, v in r.items() if k != "verified"}
             for line in log.splitlines() if line.startswith("verified=")
             for r in [dict(re.findall(r"(\w+)=(\w+)", line))]}
    full = set(cases) == set(STRATEGIES)
    if "direct" not in cases or full and "indices=2 generations=5 snapshots=1 stale=3 lateWrites=5" not in log:
        raise AssertionError(log)
    report = dict(plans=inventory(out), executor=digest(Path(exe)), rejected=errors, cases=cases,
                  diagnostics=digest(out / "verification.log"))
    if full and player:
        report.update(player=digest(Path(player)), outputs=application(player, out))
    (out / "verification.json").write_text(json.dumps(report, indent=2), encoding="utf8")


if __name__ == "__main__":
    verify(*sys.argv[1:])
