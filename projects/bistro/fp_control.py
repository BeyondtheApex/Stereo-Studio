"""Isolate Slang FP mode on the Bistro lighting entry for replay diagnostics."""
import argparse
import json
from pathlib import Path
import re
import subprocess
from tempfile import TemporaryDirectory

from bake import ENGINE, PROJECT, digest, program_digest, scene_digest


def controls(root, plan, tag, compiler):
    root = root.resolve()
    if not all(re.fullmatch(r"[a-zA-Z0-9_-]+", name) for name in (plan, tag)):
        raise ValueError("Invalid plan or tag")
    package = root / "package"
    source = package / (plan + ".ir.json")
    settings = json.loads((package / (plan + ".settings.json")).read_bytes())
    if settings["entry"] != "pipeline" or settings["fsr"] or "lightingControl" in settings or \
       digest(source) != settings["sha256"] or settings["programSha256"] != program_digest() or \
       settings["sceneDigests"] != scene_digest(root):
        raise ValueError("Expected a current native pipeline")
    for mode in ("default", "precise"):
        if any((package / f"{tag}-{mode}.{suffix}.json").exists() for suffix in ("ir", "settings")):
            raise FileExistsError("Use a fresh control tag")
    spec = json.loads((PROJECT / "shaders.json").read_bytes())["lighting"]
    if spec != dict(file="Lighting.slang", stage="compute", entry="lighting", queries=True, indexed=True):
        raise ValueError("Review compiler flags for the changed lighting interface")
    args = [compiler, PROJECT / spec["file"], "-entry", "lighting", "-stage", "compute",
            "-target", "spirv", "-profile", "spirv_1_5", "-matrix-layout-column-major",
            "-fvk-use-entrypoint-name", "-capability", "sm_5_1", "-capability", "spvRayQueryKHR"]
    version = subprocess.check_output([compiler, "-version"], stderr=subprocess.STDOUT, text=True).strip()
    with TemporaryDirectory(dir=root) as temp:
        variants = {}
        for mode in ("default", "precise"):
            spv = Path(temp) / (mode + ".spv")
            extra = ["-fp-mode", "precise"] if mode == "precise" else []
            subprocess.run([*args, *extra, "-o", spv], check=True)
            subprocess.run(["spirv-val", "--target-env", "vulkan1.4", spv], check=True)
            asm = subprocess.check_output(["spirv-dis", spv], text=True, encoding="utf8")
            count = len(re.findall(r"OpDecorate\s+%\S+\s+NoContraction\b", asm))
            variants[mode] = (spv, digest(spv), count)
        if variants["precise"][2] <= variants["default"][2]:
            raise ValueError("No additional NoContraction decorations. Use a compiler supporting precise SPIR-V.")
        for mode, (spv, sha, count) in variants.items():
            # Use the same module store and verify the new plan before publishing settings.
            blob = package / ".studio" / "renderer" / (sha + ".spv")
            if not blob.exists():
                with blob.open("xb") as f:
                    f.write(spv.read_bytes())
            if digest(blob) != sha:
                raise ValueError("Unexpected module contents")
            ir = json.loads(source.read_bytes())
            entries = [s["kernel"] for s in ir["steps"] if s.get("kernel", {}).get("entry") == "lighting"]
            if len(entries) != len(settings["views"]) or len({s["module"] for s in entries}) != 1:
                raise ValueError("Expected one common lighting module across views")
            for entry in entries:
                entry["module"] = sha
            dest = package / f"{tag}-{mode}.ir.json"
            with dest.open("x", encoding="utf8", newline="\n") as f:
                json.dump(ir, f, indent=2)
                f.write("\n")
            subprocess.run(["node", ENGINE / "authoring/build.mjs", "--renderer", "--verify", dest], check=True)
            control = dict(source=settings["sha256"], compiler=version, mode=mode, module=sha, noContraction=count)
            with (package / f"{tag}-{mode}.settings.json").open("x", encoding="utf8") as f:
                json.dump(dict(settings, sha256=digest(dest), lightingControl=control), f, indent=2)
            print(dest, control)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("plan")
    parser.add_argument("tag")
    parser.add_argument("--compiler", default="slangc")
    controls(**vars(parser.parse_args()))
