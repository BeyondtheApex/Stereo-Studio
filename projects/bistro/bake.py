"""Bake a self-contained Renderer IR with the engine's typed shader interfaces."""
import argparse
import hashlib
import json
import re
from pathlib import Path
import shutil
import subprocess

PROJECT = Path(__file__).resolve().parent
ENGINE = PROJECT.parents[1]

def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream,"sha256").hexdigest()

def program_digest():
    # Catch edits to included shaders even when an old IR and its own digest
    # still agree. Capture-only scripts and documentation do not affect plans.
    h=hashlib.sha256()
    for file in sorted(PROJECT.iterdir()):
        if file.suffix in (".ts",".slang",".slangh",".json") and file.name!="tests.ts":
            h.update(file.name.encode("utf8"))
            h.update(bytes.fromhex(digest(file)))
    return h.hexdigest()

def scene_digest(root):
    return digest(root/"scene/scene.json")+":"+digest(root/"scene/lighting.json")

def bake(root, width, height, vr=None, fsr=False, name="main", entry="pipeline", debug=False, diagnostics=()):
    root = Path(root).resolve()
    if not re.fullmatch(r"[a-zA-Z0-9_-]+",name) or entry not in ("pipeline","probe-geometry","probe","field"):
        raise ValueError("Invalid plan name or entry")
    scene = json.loads((root / "scene/scene.json").read_bytes())
    if min(width,height)<16 or (fsr and (width%2 or height%2)):
        raise ValueError("Bad render extent or nonintegral FSR target")
    if debug and (len(scene["instances"])>=16384 or any(x["count"]//3>=262144 for x in scene["meshes"])):
        raise ValueError("Primary hit ID packing exhausted")
    settings = {key: scene[key] for key in ["files", "stats", "textures"]}
    if entry!="pipeline":
        settings["files"]=[x for x in settings["files"] if x["name"]!="field"]
    elif not any(x["name"]=="field" for x in settings["files"]):
        raise ValueError("Bake the static daylight field first")
    for t in settings["textures"]:
        del t["uri"]
    mode="project" if vr is None else "stereo" if vr else "mono"
    layout=json.loads(subprocess.check_output(["node",PROJECT/"layout.ts",mode]))
    if diagnostics and entry!="pipeline":
        raise ValueError("Diagnostics require the main pipeline")
    settings.update(layout,width=width,height=height,fsr=fsr,debug=debug,entry=entry,
                    diagnostics={key:True for key in diagnostics})
    package = root / "package"
    stage = root / "author" / name
    stage.mkdir(parents=True, exist_ok=True)
    for path in PROJECT.glob("*.ts"):
        shutil.copyfile(path, stage/path.name)
    (stage / "settings.ts").write_text("export const settings=" + json.dumps(settings) + " as const\n")
    package.mkdir(exist_ok=True)
    dest = package / (name+".ir.json")
    subprocess.run(["node", ENGINE/"authoring/build.mjs", "--renderer", stage/(entry+".ts"),
                    "--project-root", stage, "--shaders", PROJECT/("probe.json" if entry=="probe" else "shaders.json"), "--out", dest,
                    "--emit-bindings", stage/"shader-ports.ts"], check=True, cwd=ENGINE)
    settings["sha256"]=hashlib.sha256(dest.read_bytes()).hexdigest()
    settings["programSha256"]=program_digest()
    settings["sceneDigests"]=scene_digest(root)
    (package/(name+".settings.json")).write_text(json.dumps(settings, indent=2))
    return dest

if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("root")
    p.add_argument("--width", type=int, default=960)
    p.add_argument("--height", type=int, default=540)
    mode=p.add_mutually_exclusive_group()
    mode.add_argument("--vr", action="store_true",default=None)
    mode.add_argument("--mono", dest="vr",action="store_false",default=None)
    p.add_argument("--fsr", action="store_true")
    p.add_argument("--debug", action="store_true")
    p.add_argument("--diagnostics", nargs="+", choices=("labels","graph","timing","resources"), default=())
    p.add_argument("--name", default="main")
    p.add_argument("--entry", default="pipeline")
    bake(**vars(p.parse_args()))
