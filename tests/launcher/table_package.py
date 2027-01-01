"""Relocate the direct and indexed paths validated on this device and compare all eye outputs."""
import argparse
import csv
import json
import os
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory

from graph_package import ROOT, run
from bundle import PHYSX, SOLVER, check, sha, shader_blob
from launcher.audit import audit
from launcher.freeze import ENTRY, RECEIPT, freeze, verify
from relocate import isolated_environment


def variants(fixture):
    log = (fixture/"table-device.log").read_text(encoding="utf8")
    check("Scalar outputs=11" in log, "Missing scalar reference")
    yield "Direct", 140
    if "Image tables enabled=0" in log:
        return
    check("Image tables enabled=1" in log, "Missing device admission")
    for size, name, draws in ((16, "Small", 44), (256, "Wide", 16)):
        if f"Table {size} requires more descriptors" in log:
            continue
        check(f"Table size={size} passes={draws} " in log, f"Missing validation for {size} images")
        yield name, draws


def snapshot(folder, log, outputs, prefix, draws):
    check("Vulkan errors=0 warnings=0" in log and "renderer frames=6 programs=1 submissions=6" in log,
          f"Unexpected renderer result: {log}")
    files = sorted((folder/"results").glob("*.bin"))
    check({p.stem for p in files} == outputs and all(p.stat().st_size for p in files),
          "Missing or unexpected output")
    size = sum(p.stat().st_size for p in files)
    rows = list(csv.DictReader((folder/"frames.csv").read_text(encoding="utf8").splitlines()))
    check([int(r["frame"]) for r in rows] == list(range(6)), "Lost a renderer frame")
    for i, row in enumerate(rows):
        check(int(row["draws"]) == draws and int(row["submissions"]) == 1 and
              int(row["readback_bytes"]) == size and float(row["gpu_ms"]) > 0 and
              not any(int(row[k]) for k in ("dispatches", "traces", "copy_bytes")),
              f"Unexpected frame work: {row}")
        if i:
            check(not any(int(row[k]) for k in ("pipeline_builds", "pipeline_hits", "upload_bytes")),
                  f"Repeated cold work: {row}")
        else:
            check(int(row["pipeline_builds"]) == 7 and int(row["pipeline_hits"]) == draws - 7,
                  f"Cold pipeline budget changed: {row}")
        # Standalone sessions retain three frame slots. Check a full reuse cycle.
        if i >= 3:
            check(int(row["allocations"]) == 0 and row["allocated_bytes"] == rows[2]["allocated_bytes"],
                  f"Slot reuse retained more memory: {row}")
    return dict(outputs={p.name.removeprefix(prefix): sha(p) for p in files},
                work=[{k:int(v) for k,v in row.items() if not k.endswith("_ms")} for row in rows])


def damage(folder, path, cwd, env):
    blob = folder/path
    original = blob.read_bytes()
    try:
        blob.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
        try:
            verify(folder)
        except ValueError as error:
            check("Launch package digest mismatch" in str(error), f"Wrong damage diagnostic: {error}")
        else:
            raise ValueError("Damaged shader passed inventory verification")
        run(folder/ENTRY, "--check", folder/RECEIPT, cwd=cwd, env=env, reject="Damaged shader module")
    finally:
        blob.write_bytes(original)


def exercise(args, root, name, draws):
    source, launch, staged = root/"项目", root/"prepared", root/"staged"
    source.mkdir(parents=True)
    doc = json.loads((args.fixture/(name+".ir.json")).read_bytes())
    prefix = name.lower()+"."
    # Independent delivery omits the other two strategies. Keep the full
    # source module directory to detect accidental copying of unrelated SPV.
    doc["steps"] = [step for step in doc["steps"] if step["name"].startswith(prefix)]
    outputs = {o["name"] for o in doc["outputs"]}
    check(len(outputs) == 11 and all(k.startswith(prefix) for k in outputs), "Unexpected output names")
    check(len(doc["steps"]) == draws and all(o["view"]["count"] == 2 for o in doc["outputs"]),
          "Unexpected table graph")
    expected = {"authoring/"+shader_blob(s[stage]["module"]) for s in doc["steps"]
                for stage in ("vertex", "fragment")}
    check(len(expected) == 8, "Unexpected number of stage modules")
    shutil.copytree(args.fixture/".studio"/"renderer", source/".studio"/"renderer")
    check(len(list((source/".studio"/"renderer").glob("*.spv"))) > len(expected), "Missing spare modules")
    (source/"Materials.ir.json").write_text(json.dumps(doc, separators=(",", ":")), encoding="utf8")
    shutil.copyfile(Path(__file__).with_name("Materials.ts"), source/"project.ts")
    run(args.node, ROOT/"tools/launcher/launch.mjs", source/"project.ts", "--prepare", "--bin", args.bin,
        "--out", launch, cwd=root)
    before = snapshot(launch, run(args.bin/ENTRY, launch/RECEIPT, cwd=root), outputs, prefix, draws)
    info = freeze(launch/RECEIPT, staged, binary=args.bin, work=Path(os.environ["FRAME_WORK"]),
                  sdk=Path(os.environ["VULKAN_SDK"]))
    files = set(info["files"])
    check({f for f in files if f.endswith(".spv")} == expected and not (PHYSX & files) and SOLVER not in files,
          "Package contains extra dependencies or is missing a module")
    moved, empty = staged.rename(root/"异地 纹理"), root/"empty"
    source.rename(root/"retired")
    launch.rename(root/"reference")
    empty.mkdir()
    env = isolated_environment()
    if "VK_ADD_LAYER_PATH" in os.environ:
        env["VK_ADD_LAYER_PATH"] = os.environ["VK_ADD_LAYER_PATH"]
    damage(moved, sorted(expected)[0], empty, env)
    check(info == verify(moved), "Restored files differ from the frozen package")
    proof = audit(args.bin.parent, moved)
    (root/"release.json").write_text(json.dumps(proof, indent=2), encoding="utf8")
    run(moved/ENTRY, "--check", moved/RECEIPT, cwd=empty, env=env)
    after = snapshot(moved, run(moved/ENTRY, moved/RECEIPT, cwd=empty, env=env), outputs, prefix, draws)
    check(before == after and not list(empty.iterdir()), "Output or location changed after relocation")
    return dict(draws=draws, modules=sorted(expected), files=len(files), **after)


def compare(args, out):
    out.mkdir(parents=True)
    reports = {name: exercise(args, out/name, name, count) for name, count in variants(args.fixture)}
    check(all(v["outputs"] == reports["Direct"]["outputs"] for v in reports.values()),
          "Indexed output differs from direct binding")
    (out/"witness.json").write_text(json.dumps(reports, indent=2), encoding="utf8")
    print("Moved and verified", *reports, "with 11 identical stereo outputs each")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--bin", type=Path, required=True)
    p.add_argument("--fixture", type=Path, required=True)
    p.add_argument("--out", type=Path)
    p.add_argument("--node", default="node")
    opts = p.parse_args()
    opts.bin = opts.bin.resolve(strict=True)
    if opts.out:
        compare(opts, opts.out.resolve())
    else:
        with TemporaryDirectory() as tmp:
            compare(opts, Path(tmp)/"tables")
