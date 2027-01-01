"""Build and run Bistro Paint with the Studio authoring SDK and native Bistro host."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

HERE = Path(__file__).resolve().parent
ENGINE = HERE.parents[1]
BISTRO = HERE.with_name("bistro")
sys.path.insert(0, str(BISTRO))
from bake import bake, digest, program_digest, scene_digest
from fetch import BISTRO as MODEL
from run import render

WORK = Path(os.environ.get("FRAME_WORK", ENGINE.parent / "engine-work")).resolve()
SCENES = WORK / "benchmarks/public-scenes"
DEFAULT_ROOT = SCENES / HERE.name
DEFAULT_SOURCE = next((p for p in [SCENES / "bistro", SCENES / "bistro-native"]
                       if (p / "build/bin/bistro.exe").is_file()), SCENES / "bistro")
CAMERAS = ("counter", "street", "terrace", "window", "shelf", "corner", "tables", "route")


def configure(source: Path) -> None:
    sys.path.insert(0, str(source / "py"))
    os.environ["FRAME_WORK"] = str(WORK)
    sdk = Path(os.environ.get("VULKAN_SDK", ""))
    if not (sdk / "Bin/slangc.exe").is_file():
        for sdk in [Path(f"{v}:/VulkanSDK/1.4.350.0") for v in "DC"]:
            if (sdk / "Bin/slangc.exe").is_file():
                break
    if (sdk / "Bin/slangc.exe").is_file():
        os.environ["VULKAN_SDK"] = str(sdk)
        os.environ["PATH"] = str(sdk / "Bin") + os.pathsep + os.environ["PATH"]
        os.environ.setdefault("VK_LAYER_PATH", str(sdk / "Bin"))


def copy_asset(source: str, target: str) -> None:
    source, target = Path(source), Path(target)
    if not target.is_file() or source.stat().st_size != target.stat().st_size:
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)


def prepare(source: Path, root: Path, stock=False, night=False) -> None:
    """Copy immutable assets and keep generated scene tables out of the original cache."""
    source, root = source.resolve(), root.resolve()
    if root == source or source in root.parents or root in source.parents:
        raise ValueError("Source and output caches must be separate")
    if not (source / MODEL / "bistro.gltf").is_file():
        raise FileNotFoundError("Install the Bistro cache with projects/bistro/native.ps1 -Stage install first")
    if not (source / "scene/field.bin").is_file():
        raise FileNotFoundError("Prepare the static daylight probes with projects/bistro/native.ps1 -Stage install")
    for entry in (root/"scene", root/"build", root/MODEL, root/"package", root/"author", root/"runs"):
        if not entry.resolve().is_relative_to(root):
            raise ValueError(f"Output directory links outside this project: {entry}")
    for folder in ("scene", "package", "build/bin", "runs"):
        (root / folder).mkdir(parents=True, exist_ok=True)
    host = Path("build/bin/bistro.exe")
    if not (root/host).is_file() or digest(source/host) != digest(root/host):
        shutil.copy2(source/host, root/host)
    if not (root/MODEL/"bistro.gltf").exists() or not (root/".assets-ready").exists():
        shutil.copytree(source / MODEL, root / MODEL, copy_function=copy_asset, dirs_exist_ok=True)
        (root/".assets-ready").write_text(MODEL, encoding="ascii")
    for name in ("scene.json","lighting.json"):
        meta = json.loads((source/"scene"/name).read_bytes())
        for item in meta["files"]:
            file = item["name"]+".bin"
            if not stock and file in ("lights.bin", "materials.bin", "lightGrid.bin"):
                continue
            if night and file in ("field.bin", "sky.bin", "irradiance.bin"):
                continue
            dst = root / "scene" / file
            if not dst.exists() or digest(dst) != item["sha256"]:
                shutil.copy2(source / "scene" / file, dst)
            if digest(dst) != item["sha256"]:
                raise ValueError(f"Scene checksum mismatch: {file}")
        if stock or (not night and name=="lighting.json"):
            shutil.copy2(source / "scene" / name, root / "scene" / name)
    if not stock:
        subprocess.run(["node", HERE/"daylight.ts", source, root, "night" if night else "day"], check=True)
    if night:
        subprocess.run(["node", HERE/"night/sky.ts", root/"scene"], check=True)
        bake_night_field(root)


def paint_digest(night=False) -> str:
    files = [HERE/"pipeline.ts", HERE/"shaders.json", HERE/"daylight.ts", HERE/"day.ts",
             *sorted(HERE.glob("*.slang")), *sorted(HERE.glob("*.slangh"))]
    if night:
        files += sorted(f for f in (HERE/"night").iterdir() if f.suffix in (".ts",".slang",".slangh",".json"))
    return hashlib.sha256("".join(f.relative_to(HERE).as_posix()+":"+digest(f) for f in files).encode()).hexdigest()


def build(root: Path, name: str, width: int, height: int, stereo: bool, debug=False,
          *, night=False, field=False) -> Path:
    if not re.fullmatch(r"[a-zA-Z0-9_-]+", name) or min(width, height) < 16:
        raise ValueError("Invalid plan name or extent")
    scene=json.loads((root/"scene/scene.json").read_bytes())
    layout=json.loads(subprocess.check_output(["node", BISTRO/"layout.ts", "stereo" if stereo else "mono"]))
    settings={k:scene[k] for k in ("files","stats","textures")}
    # geometryPasses creates one port per scene file. Reserve our lighting
    # field for its own explicitly typed graph input.
    settings["files"] = [f for f in scene["files"] if f["name"] not in ("openness","blocker")]
    settings["openness"] = next(f for f in scene["files"] if f["name"] == "openness")
    for texture in settings["textures"]:
        texture.pop("uri",None)
    entry = "field" if field else "pipeline"
    settings.update(layout, width=width, height=height, fsr=False, entry=entry, debug=debug, diagnostics={},
                    period="night" if night else "day")
    if night:
        settings["moon"]=json.loads((root/"scene/lighting.json").read_bytes())["sun"]
        settings["blockerSide"]=34
        settings["blockerBytes"]=6*settings["blockerSide"]**2*scene["stats"]["pointLights"]*8
    stage=root/"author"/name
    stage.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(BISTRO/"geometry.ts",stage/"geometry.ts")
    shutil.copyfile(HERE/("night/field.ts" if field else "pipeline.ts"),stage/(entry+".ts"))
    shutil.copyfile(HERE/("night/period.ts" if night else "day.ts"),stage/"period.ts")
    (stage/"settings.ts").write_text("export const settings="+json.dumps(settings)+" as const\n",encoding="utf-8")
    dest=root/"package"/(name+".ir.json")
    manifest=HERE/("night/shaders.json" if night else "shaders.json")
    subprocess.run(["node", ENGINE/"authoring/build.mjs", "--renderer", stage/(entry+".ts"),
                    "--project-root", stage, "--shaders", manifest, "--out", dest,
                    "--emit-bindings", stage/"shader-ports.ts"], cwd=ENGINE, check=True)
    settings.update(sha256=digest(dest),programSha256=program_digest(),sceneDigests=scene_digest(root),
                    paintSha256=paint_digest(night))
    (root/"package"/(name+".settings.json")).write_text(json.dumps(settings,indent=2)+"\n", encoding="utf-8")
    return dest


def bake_night_field(root: Path) -> None:
    """Integrate the night sky with RayQuery geometry in the independent night cache."""
    import numpy as np
    path=root/"scene/scene.json"
    meta=json.loads(path.read_bytes())
    meta["files"]=[item for item in meta["files"] if item["name"]!="field"]
    meta["sun"]=json.loads((root/"scene/lighting.json").read_bytes())["sun"]
    path.write_text(json.dumps(meta,separators=(",",":")),encoding="utf-8")
    build(root,"night-field",1280,720,False,night=True,field=True)
    out=shot(root,"night-field","field","street",frames=1,first=True,steps=True)
    raw=(out/"0-field.bin").read_bytes()
    values=np.frombuffer(raw,"<f2").reshape(meta["stats"]["probes"],6,4)
    if not np.isfinite(values).all() or values.min()<0 or values[:,:,3].max()>1 or values[:,:,:3].max()<=0:
        raise ValueError("Invalid night probe bake")
    (root/"scene/field.bin").write_bytes(raw)
    meta["files"].append(dict(name="field",bytes=len(raw),sha256=hashlib.sha256(raw).hexdigest()))
    blockers=(out/"0-blocker.bin").read_bytes()
    baked=json.loads((out/"plan.settings.json").read_bytes())
    if len(blockers)!=baked["blockerBytes"] or min(blockers)==max(blockers):
        raise ValueError("Invalid lamp visibility bake")
    (root/"scene/blocker.bin").write_bytes(blockers)
    meta["files"].append(dict(name="blocker",bytes=len(blockers),sha256=hashlib.sha256(blockers).hexdigest()))
    path.write_text(json.dumps(meta,separators=(",",":")),encoding="utf-8")
    print("Night probes",len(values),"RGB p50/95",np.percentile(values[:,:,:3],[50,95],axis=(0,1)).round(5),flush=True)


def night_scene_key(source: Path) -> str:
    # A change to the display response or capture resolution reuses the physical field.
    files=[HERE/"daylight.ts", HERE/"Daylight.slangh", *(HERE/"night"/f for f in ("Frame.slang","period.ts","field.ts","sky.ts",
                                                          "Blockers.slang","Cube.slangh"))]
    return hashlib.sha256((scene_digest(source)+program_digest()+"".join(map(digest, files))).encode()).hexdigest()


def night_scene_ready(source: Path, root: Path) -> bool:
    stamp=root/"scene/ready.json"
    if not stamp.is_file() or not (root/"scene/scene.json").is_file() or not (root/"scene/lighting.json").is_file():
        return False
    if json.loads(stamp.read_bytes()) != dict(source=night_scene_key(source), scene=scene_digest(root)):
        return False
    for name in ("scene.json","lighting.json"):
        for row in json.loads((root/"scene"/name).read_bytes())["files"]:
            file=root/"scene"/(row["name"]+".bin")
            if not file.is_file() or file.stat().st_size!=row["bytes"]:
                return False
            if row["name"] in ("field","sky","irradiance","openness","lights","lightGrid","materials","blocker") and digest(file)!=row["sha256"]:
                return False
    return ((root/MODEL/"bistro.gltf").is_file() and (root/"build/bin/bistro.exe").is_file()
            and digest(root/"build/bin/bistro.exe")==digest(source/"build/bin/bistro.exe"))


def ensure_plan(source: Path, root: Path, name: str, width: int, height: int, stereo: bool,
                debug=False, stock=False, force=False, night=False) -> None:
    if not re.fullmatch(r"[a-zA-Z0-9_-]+", name):
        raise ValueError("Invalid plan name")
    if source.resolve().is_relative_to(root.resolve()) or root.resolve().is_relative_to(source.resolve()):
        raise ValueError("Source and output caches must be separate")
    path = root / "package" / (name + ".settings.json")
    ir = root / "package" / (name + ".ir.json")
    reuse_night=night and not force and night_scene_ready(source,root)
    if path.is_file() and ir.is_file() and not force and (not night or reuse_night):
        settings=json.loads(path.read_bytes())
        if (settings.get("paintSha256") == (None if stock else paint_digest(night))
                and settings["programSha256"] == program_digest() and settings["sha256"] == digest(ir)
                and (settings["width"],settings["height"],settings["vr"],settings["debug"]) == (width,height,stereo,debug)
                and (root/"scene/scene.json").is_file() and (root/"scene/lighting.json").is_file()
                and settings["sceneDigests"] == scene_digest(root)
                and (root/"build/bin/bistro.exe").is_file() and (root/MODEL/"bistro.gltf").exists()
                and digest(root/"build/bin/bistro.exe") == digest(source/"build/bin/bistro.exe")
                and (stock or (root/"scene/openness.bin").is_file())
                and all((root/"scene"/(row["name"]+".bin")).is_file() for row in settings["files"])):
            return
    if not reuse_night:
        prepare(source,root,stock,night)
        if night:
            (root/"scene/ready.json").write_text(json.dumps(dict(source=night_scene_key(source),scene=scene_digest(root))))
    if stock:
        bake(root,width,height,stereo,name=name,debug=debug)
    else:
        build(root,name,width,height,stereo,debug,night=night)


def shot(root: Path, plan: str, tag: str, camera: str, **kwargs) -> Path:
    settings=json.loads((root/"package"/(plan+".settings.json")).read_bytes())
    if "paintSha256" in settings and settings["paintSha256"] != paint_digest(settings.get("period")=="night"):
        raise ValueError("Rebuild the changed Bistro Paint plan first")
    folder=render(root,plan,tag,camera=camera,**kwargs)
    run=json.loads((folder/"run.json").read_bytes())
    if run["warnings"] or run["errors"]:
        raise RuntimeError(f"See {folder/'player.log'} for validation failures")
    (folder/"plan.settings.json").write_text(json.dumps(settings,indent=2)+"\n",encoding="utf-8")
    return folder


def prepare_plan(source: Path, root: Path, *, width=1920, height=1080, vr=False,
                 debug=False, stock=False, night=False, force=False) -> tuple[Path, str]:
    if stock and night:
        raise ValueError("The stock control has no night mode")
    root = root.resolve() / ("stock" if stock else "night" if night else "")
    name = ("native" if stock else "night" if night else "paint") + ("-vr" if vr else "") + ("-audit" if debug else "")
    if (width, height) != (1920, 1080):
        name += f"-{width}x{height}"
    ensure_plan(source, root, name, width, height, vr, debug, stock, force, night)
    return root, name


def main() -> None:
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--source",type=Path,default=DEFAULT_SOURCE)
    p.add_argument("--root",type=Path,default=DEFAULT_ROOT)
    mode=p.add_mutually_exclusive_group()
    mode.add_argument("--stock",action="store_true",help="Use an isolated copy of unmodified Bistro for comparison")
    mode.add_argument("--night",action="store_true",help="Moonlight and practical lights in an independent night cache")
    p.add_argument("--bake",action="store_true",help="Rebuild the selected plan without rendering")
    p.add_argument("--force",action="store_true",help="Refresh the scene and rebuild")
    p.add_argument("--camera",nargs="+",choices=CAMERAS,default=["counter","street","terrace"])
    p.add_argument("--tag",default=time.strftime("paint-%Y%m%d-%H%M%S"))
    p.add_argument("--width",type=int,default=1920)
    p.add_argument("--height",type=int,default=1080)
    p.add_argument("--frames",type=int,default=96)
    p.add_argument("--warmup",type=int,default=0)
    p.add_argument("--rays",type=int,default=1)
    p.add_argument("--bounces",type=int,default=1)
    p.add_argument("--capture",default="last")
    p.add_argument("--freeze",type=float)
    for flag in ("vr","debug","validate","steps"):
        p.add_argument("--"+flag,action="store_true")
    a=p.parse_args()
    source=a.source.resolve()
    configure(source)
    root, name = prepare_plan(source, a.root, width=a.width, height=a.height, vr=a.vr, debug=a.debug,
                              stock=a.stock, night=a.night, force=a.bake or a.force)
    if not a.bake:
        for camera in a.camera:
            out=shot(root,name,a.tag+"-"+camera,camera,frames=a.frames,warmup=a.warmup,
                     capture=a.capture,validate=a.validate,steps=a.steps,freeze=a.freeze,rays=a.rays,bounces=a.bounces)
            print(out/(f"{a.frames+a.warmup-1}-image.png") if a.capture=="last" else out,flush=True)


if __name__=="__main__":
    main()
