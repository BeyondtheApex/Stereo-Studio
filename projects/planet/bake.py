"""Build a reflected Native Renderer plan from the offline scene manifest."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess

DEFAULT_SCALE=.75
DEFAULT_STEPS=176
PROJECT=Path(__file__).resolve().parent
ENGINE=PROJECT.parents[1]

def digest(path):
    with Path(path).open("rb") as fp:
        return hashlib.file_digest(fp,"sha256").hexdigest()

def program_hash():
    h=hashlib.sha256()
    for path in sorted(PROJECT.iterdir()):
        if path.suffix in (".slang",".slangh") or path.name in ("pipeline.ts","shaders.json"):
            h.update(path.name.encode())
            h.update(bytes.fromhex(digest(path)))
    return h.hexdigest()

def label(name):
    if not re.fullmatch(r"[A-Za-z0-9_-]+",name):
        raise ValueError(f"Invalid label {name!r}")
    return name

def bake(root,name="native",width=1920,height=1080,scale=DEFAULT_SCALE,steps=DEFAULT_STEPS,stereo=False,debug=False,inspect=False):
    root=Path(root).resolve()
    author=root/"author"/label(name)
    package=root/"package"
    author.mkdir(exist_ok=True,parents=True)
    package.mkdir(exist_ok=True)
    path=root/"scene/scene.json"
    scene=json.loads(path.read_bytes())
    if min(width,height)<32 or max(width,height)>8192 or not .25<=scale<=1 or not 16<=steps<=512:
        raise ValueError("Invalid extent, volume ratio or integration budget")
    desc={k:scene[k] for k in ("fields","vertices","indices","count","segments","lights")}
    desc.update(width=width,height=height,views=2 if stereo else 1,steps=steps,
                cloudWidth=round(width*scale),cloudHeight=round(height*scale),debug=debug,
                diagnostics=dict(labels=True,graph=True,timing=True,resources=True) if inspect else {})
    (author/"settings.ts").write_text("export const settings="+json.dumps(desc)+" as const\n")
    shutil.copyfile(PROJECT/"pipeline.ts",author/"pipeline.ts")
    dest=package/(name+".ir.json")
    subprocess.run(["node",ENGINE/"authoring/build.mjs","--renderer",author/"pipeline.ts",
                     "--shaders",PROJECT/"shaders.json","--project-root",author,"--out",dest,
                     "--emit-bindings",author/"ports.ts"],cwd=ENGINE,check=True)
    desc.update(ir=digest(dest),scene=digest(path),shaders=program_hash())
    (package/(name+".json")).write_text(json.dumps(desc,indent=2)+"\n")
    return dest

if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root")
    parser.add_argument("--name",default="native")
    parser.add_argument("--width",type=int,default=1920)
    parser.add_argument("--height",type=int,default=1080)
    parser.add_argument("--scale",type=float,default=DEFAULT_SCALE)
    parser.add_argument("--steps",type=int,default=DEFAULT_STEPS)
    parser.add_argument("--stereo",action="store_true")
    parser.add_argument("--debug",action="store_true")
    parser.add_argument("--inspect",action="store_true")
    bake(**vars(parser.parse_args()))
