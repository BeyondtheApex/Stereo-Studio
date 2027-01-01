"""Compare a prepared renderer session with its moved, source-free launch kit."""
import argparse
import csv
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / name) for name in ("tools", "tests/bundle")]
from bundle import PHYSX, SOLVER, check, sha
from launcher.audit import audit, cache
from launcher.freeze import ENTRY, INVENTORY, RECEIPT, freeze, verify
from relocate import isolated_environment


def run(*args, cwd, env=None, reject=None):
    proc = subprocess.run(args, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          encoding="utf-8", errors="replace", timeout=120)
    if reject:
        check(proc.returncode != 0 and reject in proc.stdout and "device=" not in proc.stdout,
              f"Expected pre-device rejection {reject}: {proc.stdout}")
        return
    check(proc.returncode == 0, f"Launch failed ({proc.returncode}): {proc.stdout}")
    return proc.stdout


def snapshot(folder, log):
    check("Vulkan errors=0 warnings=0" in log and "renderer frames=4 programs=1 submissions=4" in log,
          f"Unexpected renderer result: {log}")
    rows = list(csv.DictReader((folder/"frames.csv").read_text(encoding="utf8").splitlines()))
    check([int(r["frame"]) for r in rows] == list(range(4)), "Lost a renderer frame")
    for i, row in enumerate(rows):
        check(int(row["draws"]) == 9 and int(row["dispatches"]) == 2 and int(row["submissions"]) == 1 and
              int(row["readback_bytes"]) == 32071552 and float(row["gpu_ms"]) > 0 and
              (not i or int(row["pipeline_builds"]) == 0), f"Changed frame work: {row}")
    fields = {p.stem: sha(p) for p in (folder/"results").glob("*.bin")}
    check(set(fields) == {"color", "depth", "id", "instances", "normal", "shadow", "vertices"},
          "Renderer outputs changed")
    return fields


def check_release(build, moved, root):
    witness = audit(build, moved)
    (root/"release.json").write_text(json.dumps(witness, indent=2), encoding="utf8")
    inventory = moved/INVENTORY
    original = inventory.read_bytes()
    license_file = moved/"licenses/EnTT.txt"
    original_body = license_file.read_bytes()
    # Also try internally consistent copies. Re-hashing a foreign notice or replacing a revision
    # cannot establish a match with the local locked build.
    def rejected(reason):
        try:
            audit(build, moved)
        except ValueError as error:
            check(reason in str(error), f"Unexpected package rejection: {error}")
            return
        raise AssertionError(f"Accepted altered {reason}")

    try:
        info = json.loads(original)
        license_file.write_bytes(original_body+b" ")
        info["files"]["licenses/EnTT.txt"].update(bytes=license_file.stat().st_size, sha256=sha(license_file))
        inventory.write_text(json.dumps(info), encoding="utf8")
        rejected("Unexpected notice contents")
        license_file.write_bytes(original_body)
        info = json.loads(original)
        if info["native"]["physx"]:
            info["native"]["physx"]["commit"] = "0"*40
            inventory.write_text(json.dumps(info), encoding="utf8")
            rejected("Package and SDK revision disagree")
    finally:
        license_file.write_bytes(original_body)
        inventory.write_bytes(original)


def exercise(args, project, folder, name, override, reference):
    binary = args.bin.resolve(strict=True)
    run_dir, staged = folder/"launch", folder/"staged"
    folder.mkdir()
    prepare = [args.node, ROOT/"tools/launcher/launch.mjs", project/"project.ts", "--prepare",
               "--bin", binary, "--out", run_dir]
    if override:
        prepare += ["--set", "--bindings="+str(override)]
    run(*prepare, cwd=folder.parent)
    receipt = run_dir/RECEIPT
    selected = json.loads(receipt.read_bytes())["options"]["--bindings"]
    expected = {"project": "host.bindings.json"}
    if override:
        expected["cli"] = str((folder.parent/override).resolve())
    check(selected == expected, f"Binding provenance changed: {selected}")
    current = snapshot(run_dir, run(binary/ENTRY, receipt, cwd=folder.parent))
    if reference:
        check(current == reference, "Same actor graph changed with alternate input ownership")
    info = freeze(receipt, staged, binary=binary, work=Path(os.environ["FRAME_WORK"]),
                  sdk=Path(os.environ["VULKAN_SDK"]))
    files = set(info["files"])
    check({"authoring/studio.glb", "authoring/studio.face.json", "authoring/host.bindings.json"} <= files and
          ("authoring/World.ir.json" in files) == (name != "recorded"), "Incomplete or extra resources")
    check((PHYSX & files) == (PHYSX if name == "live" else set()) and
          (name == "live" or SOLVER not in files), "Inactive provider leaked into the package")
    frozen = json.loads((staged/RECEIPT).read_bytes())["options"]["--bindings"]
    expected["cli" if override else "project"] = "authoring/host.bindings.json"
    check(frozen == expected, "Frozen launch lost binding ownership")
    moved = staged.rename(folder/"异地 原生")
    run_dir.rename(folder/"reference")
    check_release(binary.parent, moved, folder)
    check(info == verify(moved), "Relocation changed the bundle")
    return current, moved, len(files)


def compare(args):
    root = args.out.resolve()
    root.mkdir(parents=True)
    project = root/"项目"
    project.mkdir()
    sys.path.insert(0, str(ROOT/"tests/bridge/characters"))
    from player import build, recorded_controls
    if args.fixture:
        for name in ("Mixed.ir.json", "World.ir.json", "host.bindings.json", "studio.glb", "studio.face.json"):
            shutil.copy2(args.fixture/name, project/name)
        shutil.copytree(args.fixture/".studio"/"renderer", project/".studio"/"renderer")
        shutil.copy2(args.project, project/"project.ts")
        spec = json.loads((project/"host.bindings.json").read_bytes())
    else:
        spec = build(args, project)
    recorded, pose = recorded_controls(spec)
    inputs = root/"CLI 来源"
    inputs.mkdir()
    for name in ("World.ir.json", "studio.glb", "studio.face.json"):
        shutil.copy2(project/name, inputs/name)
    ecs = dict(recorded, tables=[pose], runtime=spec["runtime"])
    sources = {}
    mode = cache(args.bin.resolve().parent)["STUDIO_PHYSICS_PROVIDER"]
    # A missing CLI input may never fall back to a valid project source.
    run(args.node, ROOT/"tools/launcher/launch.mjs", project/"project.ts", "--prepare", "--bin", args.bin,
        "--out", root/"missing", "--set", "--bindings=missing.bindings.json", cwd=root,
        reject="missing.bindings.json")
    check(not (root/"missing").exists(), "Published a missing CLI input")
    if mode == "NONE":
        run(args.node, ROOT/"tools/launcher/launch.mjs", project/"project.ts", "--prepare",
            "--bin", args.bin, "--out", root/"invalid", cwd=root, reject="excludes the solver provider")
        check(not (root/"invalid").exists(), "Published an unresolvable physical input")
    else:
        sources["live"] = None
    for name, doc in (("ecs", ecs), ("recorded", recorded)):
        path = inputs/(name+".bindings.json")
        path.write_text(json.dumps(doc), encoding="utf8")
        sources[name] = path.relative_to(root) if name == "ecs" else path
    reference, packages, counts = {}, {}, {}
    for name, override in sources.items():
        reference, packages[name], counts[name] = exercise(args, project, root/name, name, override, reference)
    project.rename(root/"source-archive")
    inputs.rename(root/"input-archive")
    env = isolated_environment()
    if "VK_ADD_LAYER_PATH" in os.environ:
        env["VK_ADD_LAYER_PATH"] = os.environ["VK_ADD_LAYER_PATH"]
    unrelated = root/"empty"
    unrelated.mkdir()
    for name, moved in packages.items():
        run(moved/ENTRY, "--check", moved/RECEIPT, cwd=unrelated, env=env)
        installed = snapshot(moved, run(moved/ENTRY, moved/RECEIPT, cwd=unrelated, env=env))
        check(installed == reference, f"Relocation changed {name} renderer output")
        check(not list(unrelated.iterdir()), "Outputs escaped the receipt directory")
    primary = next(iter(packages))
    shutil.copyfile(root/primary/"release.json", root/"release.json")
    report = {"files": counts[primary], "frames": 4, "matches": True, "outputs": reference,
              "provider": mode, "packages": counts}
    if args.reference:
        previous = json.loads(args.reference.read_bytes())
        check(previous["matches"] and previous["frames"] == report["frames"] and
              previous["outputs"] == report["outputs"], "Input sources differ across distributions")
    (root/"witness.json").write_text(json.dumps(report, indent=2), encoding="utf8")
    print(json.dumps(report))


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--out", type=Path, help="New directory to retain audit and readbacks")
    p.add_argument("--bin", type=Path, required=True)
    p.add_argument("--fixture", type=Path)
    p.add_argument("--reference", type=Path, help="Also compare a previous witness.json across builds")
    p.add_argument("--project", type=Path, default=ROOT/"tests/bridge/characters/Project.ts")
    p.add_argument("--node", default="node")
    args = p.parse_args()
    if args.out:
        compare(args)
    else:
        with TemporaryDirectory() as tmp:
            args.out = Path(tmp)/"launch"
            compare(args)
