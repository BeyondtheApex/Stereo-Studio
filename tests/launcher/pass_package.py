"""Relocate host recording, two external queues and their Slang control."""
from __future__ import annotations

import argparse
import csv
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory

from graph_package import ROOT, run
from bundle import PHYSX, SOLVER, check, sha
from launcher.audit import audit
from launcher.freeze import ENTRY, RECEIPT, freeze, verify
from relocate import isolated_environment

CASES = ROOT/"tests/gpu/renderer/pass"
sys.path.insert(0, str(CASES))
from fixtures import package

SDK = Path(os.environ["VULKAN_SDK"])
PROJECT = """import type {Project} from 'studio/launcher'
export default {
    program:'%s', solver:'none',
    launch:{
        device:{headless:true,validate:true},clock:{displayHz:90},
        playback:{frames:4},diagnostics:{profile:true,metrics:'frames.csv'},
        capture:{readback:'results'}
    }
} satisfies Project
"""


def bake(args, project, paths):
    (project/"filters").mkdir(parents=True)
    for name in ("Program.ts", "Filter.slang", "Scene.slang", "shaders.json", "filters/index.ts"):
        shutil.copyfile(CASES/name, project/name)
    for stage, binary in paths.values():
        package(project, stage, binary)
    for label, (stage, _) in {**paths, "Reference": ("control", None)}.items():
        suite = stage == "suite"
        settings = json.dumps(dict(stages=["pigment", "duet"] if suite else [stage], suite=suite, layers=2))
        (project/"settings.ts").write_text("export const settings="+settings+" as const\n", encoding="utf8")
        run(args.node, ROOT/"authoring/build.mjs", "--renderer", project/"Program.ts",
            "--project-root", project, "--shaders", project/"shaders.json", "--out", project/(label+".ir.json"),
            cwd=project.parent)
    check(not list(project.rglob("*.dll")), "Baking must not require the implementation")
    for stage, binary in paths.values():
        shutil.copyfile(binary, project/"filters"/stage/(stage+".dll"))


def prepare(args, project, name, dest, reject=None):
    entry = project/"project.ts"
    entry.write_text(PROJECT % name, encoding="utf8")
    run(args.node, ROOT/"tools/launcher/launch.mjs", entry, "--prepare", "--bin", args.bin,
        "--out", dest, cwd=project.parent, reject=reject)
    check(dest.exists() == (reject is None), "Unexpected launch publication")


def snapshot(folder, log, label):
    native, queue = label != "Reference", label in ("Shared", "Opaque")
    check("Vulkan errors=0 warnings=0" in log and "renderer frames=4 programs=1 submissions=4" in log,
          "Unexpected render pass result: "+log[-2250:])
    rows = list(csv.DictReader((folder/"frames.csv").read_text(encoding="utf8").splitlines()))
    check([int(r["frame"]) for r in rows] == list(range(4)), "Lost a frame")
    stages = 2 if label == "Suite" else 1
    calls = 1 if queue else stages + 1
    for row in rows:
        check(int(row["draws"]) == 3 and int(row["dispatches"]) == (0 if native else 2) and
              int(row["submissions"]) == 1 and int(row["readback_bytes"]) == 4128 and
              float(row["gpu_ms"]) > 0, f"Changed pass work: {row}")
        if native:
            expected = dict(pass_calls=calls, pass_dispatches=2*stages, pass_copy_bytes=0,
                            pass_instances=calls, pass_libraries=1,
                            vulkan_submissions=2 if queue else 1, external_submissions=int(queue),
                            external_waits=int(queue), ownership_barriers=12 if queue else 0,
                            imported_handles=20 if queue else 0)
            check(all(int(row[k]) == v for k, v in expected.items()) and
                  (int(row["shared_bytes"]) > 0) == queue, f"Unexpected native work: {row}")
        else:
            check("pass_calls" not in row, "Ordinary plan created a native profile")
    outputs = {path.stem: sha(path) for path in (folder/"results").glob("*.bin")}
    check(len(outputs) == 4, f"Expected two eyes with image and diagnostics: {outputs}")
    # The ordinary control starts afresh each frame. The plugin retains a
    # distinct running sum for each eye for all four frames.
    ordinal = 4 if native else 1
    pixels(folder, ordinal, stages)
    return outputs


def pixels(folder, ordinal, stages):
    for eye, key in (("A", 11), ("B", 28)):
        expected = b"".join(bytes((x+stages*key, y+stages*7, ordinal*key, 255)) for y in range(16) for x in range(32))
        stats = struct.pack("<4I", 512, key*ordinal, ordinal, key)
        check((folder/f"results/image{eye}.bin").read_bytes() == expected and
              (folder/f"results/stats{eye}.bin").read_bytes() == stats, "Invalid eye or temporal history")


def compare(args, root, project, paths):
    releases = {}
    checksums = {}
    all_files = {f"authoring/filters/{key}/{name}" for key, _ in paths.values()
                 for name in ("pass.json", key + ".dll")}
    for label in (*paths, "Reference"):
        native = label in paths
        if native:
            key, binary_path = paths[label]
            selection = f"filters/{key}/pass.json"
            manifest = "authoring/"+selection
            library = f"authoring/filters/{key}/{key}.dll"
        prepared, staged = root/(label+"-prepared"), root/(label+"-stage")
        prepare(args, project, label+".ir.json", prepared)
        receipt = prepared/RECEIPT
        checksums[label] = snapshot(prepared, run(args.bin/ENTRY, receipt, cwd=root), label)
        info = freeze(receipt, staged, binary=args.bin, work=Path(os.environ["FRAME_WORK"]), sdk=SDK)
        files = set(info["files"])
        check(not files.intersection(PHYSX | {SOLVER}), "Solver included in rendering package")
        check(set(info.get("renderPasses", ())) == ({selection} if native else set()),
              "Wrong set of plugin manifests")
        check(all_files.intersection(files) == ({manifest, library} if native else set()),
              "Wrong set of plugin files")
        if native:
            record = info["renderPasses"][selection]
            if label == "Suite":
                check(record["names"] == ["duet", "pigment"], "Missing or unused names in package")
            binary = record["binaries"][key+".dll"]
            check(binary["file"] == library and binary["sha256"] == sha(binary_path),
                  "Packaged implementation differs from the selected implementation")
        prepared.rename(root/(label+"-offline"))
        moved = staged.rename(root/("异地 "+label))
        check(verify(moved) == info, "Moved package differs from the source")
        audit(args.bin.parent, moved)
        releases[label] = moved

    project.rename(root/"source-archive")
    cwd = root/"empty"
    cwd.mkdir()
    env = isolated_environment()
    env["VK_ADD_LAYER_PATH"] = str(SDK/"Bin")
    for label, moved in releases.items():
        run(moved/ENTRY, "--check", moved/RECEIPT, cwd=cwd, env=env)
        result = run(moved/ENTRY, moved/RECEIPT, cwd=cwd, env=env)
        check(snapshot(moved, result, label) == checksums[label], "Relocated output changed")
        check(not list(cwd.iterdir()), "Outputs escaped the launch receipt")
    check(checksums["Selected"] == checksums["Shared"] == checksums["Opaque"],
          "Host, D3D12 and independent Vulkan four-frame histories differ")
    for label, (key, _) in paths.items():
        moved = releases[label]
        library = f"authoring/filters/{key}/{key}.dll"
        start = json.loads((moved/RECEIPT).read_bytes())
        start["options"]["--frames"]["cli"] = "1"
        request = moved/"first.json"
        request.write_text(json.dumps(start), encoding="utf8")
        run(moved/ENTRY, request, cwd=cwd, env=env)
        first = {p.stem: sha(p) for p in (moved/"results").glob("*.bin")}
        if label == "Suite":
            pixels(moved, 1, 2)
        else:
            check(first == checksums["Reference"], "First native frame differed from the Slang control")

        with (moved/library).open("ab") as file:
            file.write(b"changed")
        (moved/"results").rename(root/(label+"-reference"))
        proc = subprocess.run([moved/ENTRY, moved/RECEIPT], cwd=cwd, env=env, encoding="utf8",
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, errors="replace", timeout=60)
        check(proc.returncode and "digest mismatch" in proc.stdout and not (moved/"results").exists(),
              "Modified pass was accepted: "+proc.stdout[-850:])
    print(json.dumps(dict(host=sha(args.bin/ENTRY), dll=sha(args.pass_dll), queue=sha(args.queue_dll),
                          opaque=sha(args.opaque_dll), frames=4,
                          tamper_rejected=True, first_frame=checksums["Reference"], outputs=checksums), sort_keys=True))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--node", default="node")
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--pass-dll", type=Path, required=True)
    parser.add_argument("--queue-dll", type=Path, required=True)
    parser.add_argument("--opaque-dll", type=Path, required=True)
    args = parser.parse_args()
    args.bin = args.bin.resolve(strict=True)
    args.pass_dll = args.pass_dll.resolve(strict=True)
    args.queue_dll = args.queue_dll.resolve(strict=True)
    args.opaque_dll = args.opaque_dll.resolve(strict=True)
    paths = {"Selected": ("pigment", args.pass_dll), "Shared": ("prism", args.queue_dll),
             "Opaque": ("relay", args.opaque_dll), "Suite": ("suite", args.opaque_dll)}
    with TemporaryDirectory(prefix="studio-pass-release-") as folder:
        root = Path(folder)
        project = root/"着色 项目"
        bake(args, project, paths)
        compare(args, root, project, paths)
