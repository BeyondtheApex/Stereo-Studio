"""Real scene overrides with different assets and Slang libraries under the same names."""
import argparse
import json
import os
from pathlib import Path
import shutil
import struct
import tempfile

from check import HERE, ROOT, invoke, isolated_environment, require
from command_package import refused
from bundle import builtins_layout, sha, shader_blob, template_data
from launcher.freeze import ENTRY, INVENTORY, RECEIPT, freeze, verify


def library(binary, private, dest):
    # Use the compiled public fixture for the project library. Keep the same
    # native exposure, pressure and cutout shaders as the original library.
    doc = json.loads((binary/"spv/templates.json").read_bytes())
    alternative = json.loads((private/"templates.json").read_bytes())
    original = dict(doc["entries"])
    doc["entries"].update(alternative["entries"])
    doc["streams"].update(alternative["streams"])
    require(doc["entries"] != original, "Test library must differ from the original")
    (dest/".studio/renderer").mkdir(parents=True)
    for entry in doc["entries"].values():
        path = shader_blob(entry["module"])
        shutil.copyfile(next(base/path for base in (private, binary/"spv") if (base/path).is_file()), dest/path)
    (dest/"templates.json").write_text(json.dumps(doc), encoding="utf8")


def mask_actor(path):
    # Keep the real bones, clips, texture and all buffer offsets. Alter only
    # this isolated copy, after recording the fully opaque reference.
    raw = path.read_bytes()
    length, tag = struct.unpack_from("<I4s", raw, 12)
    require(tag == b"JSON", "Missing actor document")
    doc = json.loads(raw[20:20 + length])
    for material in doc["materials"]:
        material.update(alphaMode="MASK", alphaCutoff=.5)
        material["pbrMetallicRoughness"]["baseColorFactor"] = [1, 1, 1, 0]
    encoded = json.dumps(doc).encode()
    encoded += b" " * (-len(encoded) % 4)
    body = struct.pack("<I4s", len(encoded), tag) + encoded + raw[20 + length:]
    path.write_bytes(raw[:8] + struct.pack("<I", len(body) + 12) + body)


def playback(host, folder, cwd):
    env = isolated_environment()
    for key in ("VK_ADD_LAYER_PATH", "VK_LAYER_VALIDATE_SYNC"):
        if key in os.environ:
            env[key] = os.environ[key]
    log = invoke(host, folder/RECEIPT, cwd=cwd, env=env)
    require("Vulkan errors=0 warnings=0" in log and "physics=inactive" in log, log[-1600:])
    layers = {p.relative_to(folder).as_posix():sha(p) for p in sorted(folder.rglob("*.png"))}
    require(len(layers) == 8 and not list(cwd.iterdir()), layers)
    return layers, sha(folder/"views.csv"), sha(folder/"actors.csv")


def exercise(root, args):
    host = args.host.resolve(strict=True)
    binary = host.parent
    old, cwd = root/"original", root/"empty"
    cwd.mkdir()
    project, caller = old/"作品", old/"operator"
    for folder, name in ((project, "studio"), (caller, "companion")):
        (folder/"models").mkdir(parents=True)
        for suffix in (".glb", ".face.json"):
            shutil.copyfile(binary/"assets/characters"/(name+suffix), folder/"models"/("lead"+suffix))
    for source, key in (("inside-none", "base"), ("scene-shading", "private")):
        invoke(args.node, ROOT/"authoring/build.mjs", HERE/(source+".ts"), "--project-root", HERE,
               "--out", project/(key+".ir.json"), cwd=caller)
        script = (HERE/"scene-assets.ts").read_text(encoding="utf8").replace("base.ir.json", key+".ir.json")
        (project/(key+".ts")).write_text(script, encoding="utf8")
    module = json.loads((project/"private.ir.json").read_bytes())["shading"]["module"]
    private = project/".studio/pipelines"/module
    library(binary, private, project/"library")
    shutil.copytree(binary/"spv", caller/"library")
    options = dict(binary=binary, work=Path(os.environ["FRAME_WORK"]), sdk=Path(os.environ["VULKAN_SDK"]))
    results = {}

    def run(label, key="base", avatar=False, shaders=False):
        source = project/(key+".ts")
        prepared = old/label
        chosen = {}
        overrides = []
        for flag, use, name in (("--avatar", avatar, "models/lead.glb"), ("--spv", shaders, "library")):
            chosen[flag] = (caller if use else project)/name
            if use:
                overrides.extend(("--set", flag+"="+name))
        invoke(args.node, ROOT/"tools/launcher/launch.mjs", source, "--bin", binary,
               "--out", prepared, "--prepare", *overrides, cwd=caller)
        data = json.loads((prepared/RECEIPT).read_bytes())
        for flag, file in chosen.items():
            provenance = data["options"][flag]
            relative = "models/lead.glb" if flag == "--avatar" else "library"
            require(provenance["project"] == relative and ("cli" in provenance) == file.is_relative_to(caller),
                    provenance)
            if "cli" in provenance:
                require(Path(provenance["cli"]).is_absolute() and Path(provenance["cli"]).samefile(file), provenance)
        expected = playback(host, prepared, cwd)
        program = json.loads((project/(key+".ir.json")).read_bytes())
        manifest = (chosen["--spv"]/"templates.json").read_bytes()
        aliases, narrowed = template_data(manifest, builtins_layout(program), subset=True)
        if label == "cutout":
            require(set(aliases) == {"integrateExposure", "shadowCutoutVertex", "shadowCutoutDepth"}, aliases)
        if label == "authored":
            blob = chosen["--spv"]/shader_blob(next(iter(aliases.values())))
            original = blob.read_bytes()
            blob.write_bytes(original+b"oops")
            refused(lambda: freeze(prepared/RECEIPT, root/"broken", **options), "Shader digest mismatch")
            blob.write_bytes(original)
            for flag, name in (("--avatar", "../operator/models/lead.glb"), ("--spv", "../operator/library")):
                bad = prepared/"bad.json"
                bad.write_text(json.dumps(data | {"options":data["options"] | {flag:{"project":name}}}), encoding="utf8")
                invoke(host, "--check", bad, cwd=cwd, code=1, reason="project-relative")
                refused(lambda: freeze(bad, root/"outside", **options), "Unsafe Windows path")
        with tempfile.TemporaryDirectory(dir=root) as temp:
            stage = Path(temp)/"stage"
            # The modified GLB has a new digest. Supply its attribution explicitly.
            notices = [ROOT/"assets/characters/LICENSE.txt", root/"credit.txt"] if label == "cutout" else []
            inventory = freeze(prepared/RECEIPT, stage, notices=notices, **options)
            moved = stage.rename(Path(temp)/"发布 移位")
            output = moved/"authoring/overrides/avatar/lead.glb"
            files = inventory["files"]
            require(sha(output) == sha(chosen["--avatar"]) and
                    sha(output.with_suffix(".face.json")) == sha(chosen["--avatar"].with_suffix(".face.json")) and
                    "authoring/assets/characters/studio.glb" not in files, "Wrong avatar or sidecar")
            if notices:
                for i, path in enumerate(notices, 1):
                    require(sha(moved/f"licenses/Additional-{i:02}.txt") == sha(path), "Missing derived actor credit")
            else:
                require({"licenses/Asset-credits.txt", "licenses/Grab3D.txt"} <= files.keys(), "Missing credits")
            require((moved/"spv/templates.json").read_bytes() == narrowed and
                    all(files["spv/"+shader_blob(value)]["sha256"] == value for value in aliases.values()),
                    "Wrong built-in shader store")
            require((f"authoring/.studio/pipelines/{module}/manifest.json" in files) == (key == "private"),
                    "Private material closure changed")
            retired = old.rename(root/"retired")
            require(verify(moved) == inventory, "Moved package did not verify")
            if key == "private":
                # Even a recomputed inventory cannot change the program's private
                # shader identity, drop a selected credit or publish an unused stage.
                index = moved/INVENTORY
                initial = index.read_bytes()
                credit = "licenses/Additional-01.txt" if notices else "licenses/Grab3D.txt"
                saved = (moved/credit).rename(root/"saved")
                modified = json.loads(initial)
                del modified["files"][credit]
                index.write_text(json.dumps(modified), encoding="utf8")
                refused(lambda: verify(moved), "Missing required native file or notice")
                saved.rename(moved/credit)
                shader = next(name for name in files if name.endswith(".spv") and name.startswith("authoring/"))
                item = moved/shader
                original = item.read_bytes()
                item.write_bytes(original+b"oops")
                modified = json.loads(initial)
                modified["files"][shader] = {"bytes":item.stat().st_size, "sha256":sha(item)}
                index.write_text(json.dumps(modified), encoding="utf8")
                refused(lambda: verify(moved), "Shader digest mismatch")
                item.write_bytes(original)
                index.write_bytes(initial)
                require(verify(moved) == inventory, "Original private library was not restored")
            exe = moved/ENTRY
            invoke(exe, "--check", moved/RECEIPT, cwd=cwd)
            require(playback(exe, moved, cwd) == expected, "Frozen scene changed "+label)
            retired.rename(old)
            print("Verified", label, "8 layers", "stages", len(aliases), "avatar", sha(output),
                  "templates", sha(moved/"spv/templates.json"))
        results[label] = expected[0]

    run("authored")
    run("original", shaders=True)
    run("combined", avatar=True, shaders=True)
    run("material", key="private", shaders=True)
    (root/"credit.txt").write_text(
        "Grab3D, Woman in Sweater, https://grab3d.com/models/characters/woman-in-sweater/\n"
        "Test fixture derived from the studio actor with a masked base color.\n", encoding="utf8")
    mask_actor(project/"models/lead.glb")
    run("cutout", key="private", shaders=True)
    require(results["material"] != results["cutout"], "Private material ignored the imported alpha cutoff")
    require(results["authored"] != results["original"] != results["combined"], "Override did not affect rendering")
    require(results["material"] == results["authored"], "Built-in override displaced the private scene material")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--node", required=True)
    parser.add_argument("--host", type=Path, required=True)
    with tempfile.TemporaryDirectory(prefix="scene-inputs-") as temp:
        exercise(Path(temp), parser.parse_args())
