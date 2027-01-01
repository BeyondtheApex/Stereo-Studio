"""Import the supplied Sixth Street blend and run the existing Bistro Paint graphs."""
from __future__ import annotations

import argparse
import importlib.util
import json
from pathlib import Path, PureWindowsPath
import re
import stat
import subprocess
import sys
import zipfile

import project

DEFAULT_ROOT = project.SCENES / "sixth-street-paint"
PROFILE = project.HERE / "scene_import/sixth.json"
SCENE_DIR = "ZZZ_SIXTH_STREET"
BLEND = "ZZZ_SIXTH_STREET_unpacked.blend"


def unpack(archive, root):
    # Reject external paths and symlinks before writing anything. The archive
    # contains art only. Never source scripts or executable files from it.
    dest=(root/"source").resolve()
    if not dest.is_relative_to(root):
        raise ValueError("Invalid unpack directory")
    dest.mkdir(exist_ok=True)
    with zipfile.ZipFile(archive) as bundle:
        targets=set()
        for entry in bundle.infolist():
            path=PureWindowsPath(entry.filename)
            if (path.anchor or ".." in path.parts or not path.parts or path.parts[0]!=SCENE_DIR
                    or any(":" in k or k.rstrip(" .")!=k for k in path.parts) or path in targets
                    or stat.S_ISLNK(entry.external_attr >> 16) or not (dest/path).resolve().is_relative_to(dest)
                    or (not entry.is_dir() and path.suffix.lower() not in (".png",".mp4",".blend"))):
                raise ValueError(f"Unexpected entry {entry.filename}")
            targets.add(path)
        if PureWindowsPath(SCENE_DIR,BLEND) not in targets:
            raise ValueError("The requested scene is missing")
        if sum(x.file_size for x in bundle.infolist())>8*2**30:
            raise ValueError("Unexpected Sixth Street archive size")
        for entry in bundle.infolist():
            if entry.is_dir():
                continue
            target=dest/PureWindowsPath(entry.filename)
            if target.exists():
                if not target.is_file() or target.stat().st_size!=entry.file_size:
                    raise ValueError(f"Local source differs from the archive: {target}")
                import zlib
                if zlib.crc32(target.read_bytes())!=entry.CRC:
                    raise ValueError(f"Local source differs from the archive: {target}")
            else:
                bundle.extract(entry,dest)
    return dest/SCENE_DIR


def build(args, preset):
    from scene_import.lighting import bake_daylight, rig
    from scene_import.scene import save

    root, source=args.root, args.source
    blender=args.blender or next(iter(sorted(source.glob("blender-*/blender.exe"),reverse=True)),None)
    if not blender or not blender.is_file():
        raise FileNotFoundError("Specify the local Blender 4.5 executable with --blender")
    sys.path.insert(0,str(root/"py"))
    if importlib.util.find_spec("ispc_texcomp") is None:
        raise ImportError(f"Install ispc_texcomp==1.0.1 into {root/'py'} for BC7 compression")
    directory=unpack(args.archive,root) if args.archive else root/"source"/SCENE_DIR
    blend=directory/BLEND
    if not blend.is_file():
        raise FileNotFoundError("Specify the original ZIP with --archive")
    logs=root/"logs"
    logs.mkdir(exist_ok=True)
    scripts=project.HERE/"scene_import"
    before=project.digest(blend)
    with (logs/"extract.log").open("w") as log:
        # Blender's parallel tangent reduction can differ in the last bit.
        # Keep geometry reproducible while leaving texture compression parallel.
        subprocess.run([blender,"--factory-startup","--threads","1","--background","--disable-autoexec",blend,
                        "--python-exit-code","2","--python",scripts/"extract_blend.py","--",
                        root/"raw/scene","--collection",preset["collection"]],
                       stdout=log,stderr=subprocess.STDOUT,check=True)
    if before!=project.digest(blend):
        raise ValueError("Source changed during extraction")
    subprocess.run([sys.executable,"-B","-u",scripts/"textures.py",root,directory,source,
                    str(args.texture_size),str(args.workers)],check=True)
    bake_daylight(root,source)
    for night in (False,True):
        rig(root,source,night)
    save(root/"import.json",dict(archiveSha256=project.digest(args.archive) if args.archive else None,
         blendSha256=before,textureLimit=args.texture_size,blender=blender.parent.name,
         profile=project.digest(PROFILE),day=project.scene_digest(root/"day"),night=project.scene_digest(root/"night"),
         code={p.name:project.digest(p) for p in scripts.iterdir() if p.is_file()}))


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root",type=Path,default=DEFAULT_ROOT)
    parser.add_argument("--source",type=Path,default=project.DEFAULT_SOURCE,help="Installed native host and SDK data")
    parser.add_argument("--archive",type=Path,help="Original ZZZ_SIXTH_STREET.zip, implies --prepare")
    parser.add_argument("--prepare",action="store_true",help="Extract meshes, pack textures and bake both rigs")
    parser.add_argument("--blender",type=Path,help="Override Blender executable")
    parser.add_argument("--workers",type=int,default=6,choices=range(1,17))
    parser.add_argument("--texture-size",type=int,default=2048,choices=(512,1024,2048))
    parser.add_argument("--period",choices=("day","night","both"),default="both")
    parser.add_argument("--camera",nargs="+",help="Saved pose IDs from scene_import/sixth.json")
    parser.add_argument("--tag",default="street03")
    parser.add_argument("--width",type=int,default=1920)
    parser.add_argument("--height",type=int,default=1080)
    parser.add_argument("--frames",type=int,default=48)
    parser.add_argument("--vr",action="store_true",help="Two native views for stills")
    parser.add_argument("--stills",action="store_true",help="Render matching stills, the default action")
    parser.add_argument("--details",action="store_true",help="Also capture the window and interior views at 1280x720")
    parser.add_argument("--movies",action="store_true",help="12 second mono travelling clips at 1080p60")
    parser.add_argument("--gallery",action="store_true",help="Validate and publish a complete 1080p mono pair")
    args=parser.parse_args()
    if not re.fullmatch("[a-zA-Z0-9_-]+",args.tag):
        parser.error("Invalid output tag")
    if args.tag in ("street01","street02"):
        parser.error("street01 and street02 are archived comparisons. Specify a different --tag.")
    if (args.width,args.height,args.frames,args.vr)!=(1920,1080,48,False) and args.tag=="street03":
        parser.error("Use a new --tag for other output sizes, sample counts or VR")
    args.source=args.source.resolve()
    args.root=args.root.resolve()
    for reserved in (args.source,project.DEFAULT_ROOT,project.ENGINE):
        if reserved.resolve().is_relative_to(args.root) or args.root.is_relative_to(reserved.resolve()):
            parser.error(f"Use an independent output directory outside {reserved}")
    args.root.mkdir(parents=True,exist_ok=True)
    project.configure(args.source)
    preset=json.loads(PROFILE.read_bytes())
    angles=preset["cameras"]
    if args.camera and not set(args.camera).issubset(angles):
        parser.error("Available cameras: "+", ".join(angles))
    if args.archive or args.prepare:
        build(args,preset)
    periods=("day","night") if args.period=="both" else (args.period,)
    if args.stills or not (args.movies or args.gallery or args.details):
        from scene_import.lighting import prepare_plan
        from scene_import.player import play
        for mode in periods:
            folder=args.root/mode
            if not (folder/"scene/scene.json").is_file():
                parser.error("Import the supplied ZIP first using --archive")
            name=prepare_plan(folder,mode=="night",args.width,args.height,stereo=args.vr)
            for camera in args.camera or angles:
                out=play(folder,args.source,name,f"{args.tag}-{camera}",angles[camera],
                         frames=args.frames,exposure=preset["exposure"][mode],steps=True)
                print(out/f"{args.frames-1}-image.png",flush=True)
    if args.details:
        from scene_import.lighting import prepare_plan
        from scene_import.player import play
        from scene_import.gallery import detail_tag
        for mode in periods:
            folder=args.root/mode
            plan=prepare_plan(folder,mode=="night",1280,720)
            for camera,pose in preset["details"].items():
                play(folder,args.source,plan,f"{detail_tag(args.tag)}-{camera}",pose,
                     frames=24,exposure=preset["exposure"][mode])
    if args.movies:
        from scene_import.tour import record,pair
        for mode in periods:
            record(args.root,args.source,preset,mode)
        if len(periods)==2:
            pair(args.root)
    if args.gallery:
        from scene_import.gallery import publish
        publish(args.root,preset,args.tag)


if __name__=="__main__":
    main()
