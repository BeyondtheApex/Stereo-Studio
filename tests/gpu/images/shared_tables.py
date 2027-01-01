"""Check descriptor sharing across vertex and fragment stages on both admission paths."""
from copy import deepcopy
import json
import os
from pathlib import Path
import sys

from formats import HERE, ROOT, run


def check(node, admit, executor, dest):
    out = Path(dest).resolve()
    out.mkdir(parents=True, exist_ok=True)
    os.environ["VK_ADD_LAYER_PATH"] = str(Path(os.environ["VULKAN_SDK"]) / "Bin")
    build = [node, ROOT / "authoring/build.mjs", "--renderer"]
    plan = out / "SharedTables.ir.json"
    bake = [*build, HERE / "SharedTables.ts", "--shaders", HERE / "shared-tables.json", "--out", plan]
    run(*bake, out=out)
    run(*bake, "--check", out=out)
    run(*build, "--verify", plan, out=out)
    run(admit, "--check", plan, out=out)
    doc = json.loads(plan.read_bytes())

    def reject(name, mutate, native="incompatible table layout", sdk="incompatible shared binding"):
        other = deepcopy(doc)
        steps = {s["name"]: s for s in other["steps"]}
        mutate(steps)
        bad = out / (name + ".ir.json")
        bad.write_text(json.dumps(other), encoding="utf8")
        for command, expected in (([*build, "--verify"], sdk), ([admit, "--check"], native)):
            actual = run(*command, bad, out=out, reject=True)
            if expected not in actual:
                raise AssertionError((name, expected, actual))
        print("dual rejection", name)

    def fragment(steps):
        return steps["shared"]["fragment"]["args"][0]

    for option, value in (("capacity", 9), ("variable", 4), ("updateAfterBind", False)):
        reject(option, lambda steps: fragment(steps)["table"].update({option: value}))
    reject("reordered", lambda steps: fragment(steps)["views"].reverse(), "incompatible shared binding")

    # Both declarations and their SPIR-V must be valid in isolation, and the
    # count, allocation and binding flags must agree across the two stages.
    for stage in ("vertex", "fragment"):
        def mix(steps):
            shader = deepcopy(steps["shared"][stage])
            shader["args"][0]["table"] = {"capacity": 2}
            steps["fixed"][stage] = shader

        reject("runtime-" + stage, mix)

    reject("higher-binding", lambda steps: steps["extra"]["vertex"]["args"][0]["table"].update(variable=2),
           "highest binding", "highest binding")
    output = run(executor, plan, out=out)
    if "shared=2 active=2 allocated=8 writes=7 late=2 outputs=3" not in output:
        if "Optional shared-table features unavailable" in output:
            print(output, end="")
            return 77
        raise AssertionError(output)
    print(output, end="")
    return 0


if __name__ == "__main__":
    sys.exit(check(*sys.argv[1:]))
