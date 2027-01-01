"""Verify project-selected cold solver bindings and revalidate their receipts."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import tempfile

from check import ROOT, invoke, require, isolated_environment


def project(args, folder):
    for scene in ("relay", "late-train"):
        shutil.copyfile(ROOT / "creation" / (scene + ".ir.json"), folder / (scene + ".ir.json"))
    invalid = folder / "ordinary.dll"
    shutil.copyfile(args.ordinary, invalid)
    source = folder / "project.ts"
    launch = dict(device=dict(headless=True), playback=dict(frames=12), clock=dict(displayHz=30, physicsHz=120),
                  scene=dict(size=dict(width=448, height=252), shadow=256),
                  capture=dict(disabled=True, sequence="eyes", every=11),
                  diagnostics=dict(profile=True, events="events.jsonl", views="views.csv"))

    def prepare(name, solver, *, active=True, reject=None, modules=None, failure=1):
        receipt = folder / name
        spec = dict(program="relay.ir.json" if active else "late-train.ir.json", launch=launch)
        if solver is not None:
            spec["solver"] = solver
        if modules:
            spec["modules"] = modules
        source.write_text("import type {Project} from 'studio/launcher'\n"
                          f"export default {json.dumps(spec)} satisfies Project\n", encoding="utf8")
        invoke(args.node, ROOT / "tools/launcher/launch.mjs", "--bin", args.host.parent, source,
               "--prepare", "--out", receipt, cwd=folder, code=failure if reject else 0, reason=reject)
        if reject:
            require(not receipt.exists(), "Published a rejected project")
            return
        manifest = receipt / "launch.json"
        data = json.loads(manifest.read_bytes())
        if solver is None:
            require("solver" not in data, "Implicit registration became explicit")
        elif isinstance(solver, str):
            require(data["solver"] == solver, "Lost solver policy")
        else:
            require(data["solver"]["sha256"] == hashlib.sha256((folder / solver["module"]).read_bytes()).hexdigest(),
                    "Solver was not fingerprinted")
        return manifest

    def play(receipt, active):
        # Preserve the SDK path only for validation; execution below does not
        # use Node, developer tools or a project-specific DLL search path.
        out = invoke(args.host, receipt, cwd=folder, env=isolated_environment())
        expected = "direct" if active else "inactive"
        report = re.search(r"physics steps=(\d+).* errors=0 warnings=0 sdk_submits=(\d+)", out)
        inputs = re.search(r"solver_input_batches=(\d+) solver_input_rows=(\d+) solver_input_bytes=(\d+)", out)
        require(report and inputs and f"physics={expected}" in out and
                all((int(n) > 0) == active for n in report.groups()) and report[1] == inputs[1] and
                "Vulkan errors=0 warnings=0" in out and "dropped_events=0" in out, out)
        images = {p.name: hashlib.sha256(p.read_bytes()).hexdigest()
                  for p in (receipt.parent / "eyes").glob("*.png")}
        require(len(images) == 4 and images["f000000.png"] != images["f000000-right.png"], "Missing eyes")
        print(receipt.parent.name, expected, report[1], inputs[0], flush=True)
        return (images, (receipt.parent / "events.jsonl").read_bytes(), (receipt.parent / "views.csv").read_bytes())

    prepare("off-invalid", "none", reject="world.physics port studio_solver_v1")
    play(prepare("off", "none", active=False), False)
    # An ordinary world-task module cannot stand in for a solver. Dormant
    # projects can still reference it without reaching its entry point.
    selected = dict(module=invalid.name)
    play(prepare("idle", selected, active=False), False)
    prepare("wrong-abi", selected, reject="Missing studio_solver_v1")
    prepare("duplicate", selected, reject="Duplicate input", modules=[invalid.name], failure=2)
    if args.mode == "NONE":
        prepare("implicit-absent", None, reject="excludes the solver provider")
        prepare("absent", "physx", reject="excludes the solver provider")
        play(prepare("implicit-idle", None, active=False), False)
        return
    expected = play(prepare("configured", "physx"), True)
    if args.mode == "MODULE":
        chosen = folder / "project-solver.dll"
        shutil.copyfile(args.host.parent / "studio_physx.dll", chosen)
        receipt = prepare("custom", dict(module=chosen.name))
        require(play(receipt, True) == expected, "Changing registration altered stereo, events or views")
        # Change only the disposable project copy. Verify the archived
        # fingerprint before any module, device or world initialization.
        shutil.copyfile(invalid, chosen)
        invoke(args.host, "--check", receipt, cwd=folder, code=1, reason="Input digest mismatch")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--node", type=Path, required=True)
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("--ordinary", type=Path, required=True)
    parser.add_argument("--mode", choices=["MODULE", "BUILTIN", "NONE"], required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=Path(os.environ['FRAME_WORK']), prefix="Solver 项目 ") as tmp:
        project(args, Path(tmp))
    print("PASS project solver", args.mode)
