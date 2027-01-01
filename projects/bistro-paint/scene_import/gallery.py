"""Publish verified matching views as a local slider and compact JPEG previews."""
import json
import os
from pathlib import Path
import re
import numpy as np
from PIL import Image, ImageDraw, ImageFont

from compare import lab
import project
from scene_import.scene import save
from scene_import.evidence import lighting_report, room_sheet, edge_report


def thumbnail(im, path, quality=90):
    while True:
        im.save(path,quality=quality,subsampling=2,optimize=True)
        if path.stat().st_size<295000 or quality<=62:
            break
        quality-=4


def detail_tag(tag):
    return "facade"+tag[6:] if tag.startswith("street") else tag+"-detail"


def verify(folder, period, pose, rig, *, width=1920, height=1080, frames=48):
    run=json.loads((folder/"run.json").read_bytes())
    cfg=run["config"]
    settings=json.loads((folder/"plan.settings.json").read_bytes())
    if (run["errors"] or run["warnings"] or not cfg["validate"] or cfg["frames"]!=frames or
            cfg["width"]!=width or cfg["height"]!=height or cfg["vr"] or run["gpu"]["submissions"]!=frames):
        raise ValueError(f"Unverified capture {folder}")
    # A source-only newline change can leave the compiled renderer identical.
    # Validate the actual program and its inputs against today's build.
    prefix=rig/"package"/f"paint-{width}x{height}"
    current=json.loads(prefix.with_suffix(".settings.json").read_bytes())
    recorded=json.loads((folder/"pose.json").read_bytes())
    expected=dict(pose)
    for view in (recorded,expected):
        view.pop("label",None)
    if (settings["period"]!=period or current["paintSha256"]!=project.paint_digest(period=="night")
            or current["programSha256"]!=project.program_digest()
            or current["sha256"]!=project.digest(prefix.with_suffix(".ir.json"))
            or dict(settings,paintSha256=current["paintSha256"])!=current
            or cfg["planSha256"]!=settings["sha256"] or cfg["sceneDigests"]!=project.scene_digest(rig)
            or recorded!=expected):
        raise ValueError(f"Outdated pose or light rig {folder}")
    if project.digest(folder/"parameters.bin")!=cfg["parametersSha256"]:
        raise ValueError(f"Parameters mismatch {folder}")
    camera=np.fromfile(folder/"parameters.bin","<f4").reshape(-1,14,4)
    camera[:,3,3]=0
    camera[:,4,:]=0
    image=folder/f"{frames-1}-image.png"
    rgb=Image.open(image).convert("RGB")
    gpu=np.fromfile(folder/f"{frames-1}-image.bin","u1").reshape(height,width,4)
    if not np.array_equal(np.asarray(rgb),gpu[:,:,:3]):
        raise ValueError(f"PNG differs from recorded pixels {folder}")
    L,a,b=np.moveaxis(lab(gpu[::2,::2,:3]),-1,0)
    if L.std()<5:
        raise ValueError(f"Low-contrast frame. Check camera clearance {folder}")
    return image,camera,rgb,dict(sha256=project.digest(image),plan=cfg["planSha256"],device=run["adapter"],
             LP05P50P95=np.percentile(L,[5,50,95]).round(2).tolist(),
             medianChroma=round(float(np.median(np.hypot(a,b))),2))


def detail_views(root, preset, tag, dest):
    views=preset["details"]
    folders={(key,mode):root/mode/"runs"/(detail_tag(tag)+"-"+key)
             for key in views for mode in ("day","night")}
    if not all((folder/"23-image.png").is_file() for folder in folders.values()):
        return {}
    # Do not link older detail captures if the main scene has since changed.
    digests={m:project.scene_digest(root/m) for m in ("day","night")}
    if any(json.loads((f/"input.json").read_bytes())["sceneDigests"]!=digests[mode]
           for (_,mode),f in folders.items()):
        return {}
    data={}
    evidence={}
    for key,pose in views.items():
        data[key]=dict(label=pose["label"])
        evidence[key]={}
        ref=None
        for mode in ("day","night"):
            file,camera,rgb,check=verify(folders[key,mode],mode,pose,root/mode,width=1280,height=720,frames=24)
            if ref is not None and not np.array_equal(camera,ref):
                raise ValueError(f"Camera mismatch at {key}")
            ref=camera
            small=dest/"previews"/f"detail-{mode}-{key}.jpg"
            thumbnail(rgb.resize((320,180),Image.Resampling.LANCZOS),small,87)
            data[key][mode]=os.path.relpath(file,dest).replace(os.sep,"/")
            data[key][mode+"Small"]=small.relative_to(dest).as_posix()
            evidence[key][mode]=check
    save(dest/"interior-checks.json",evidence)
    return data


def edge_views(root, dest, tag, manifest, interior):
    """Match the saved lighting revision to new captures with identical inputs."""
    if tag=="street02":
        return {}
    views={**interior,**manifest}
    pairs={"day":{},"night":{}}
    for key in views:
        detail=key in interior
        last=23 if detail else 47
        old=detail_tag("street02") if detail else "street02"
        for mode,group in pairs.items():
            folder=root/mode/"runs"/f"{old}-{key}"
            file=folder/f"{last}-image.png"
            if not file.exists():
                return {}
            current=(dest/views[key][mode]).resolve().parent
            old_input=json.loads((folder/"input.json").read_bytes())
            new_input=json.loads((current/"input.json").read_bytes())
            if (project.digest(folder/"parameters.bin")!=project.digest(current/"parameters.bin")
                    or any(old_input[k]!=new_input[k] for k in ("sceneDigests","programSha256","playerSha256"))):
                return {}
            with Image.open(file) as src:
                rgb=src.convert("RGB")
            raw=np.fromfile(folder/f"{last}-image.bin","u1").reshape(rgb.height,rgb.width,4)
            if not np.array_equal(raw[:,:,:3],np.asarray(rgb)):
                raise ValueError(f"Invalid edge baseline at {key} in {mode}")
            small=dest/"previews"/f"edge-old-{mode}-{key}.jpg"
            thumbnail(rgb.resize((320,180),Image.Resampling.LANCZOS),small,87)
            group[key]=dict(label=views[key]["label"],details=detail,
                            day=os.path.relpath(file,dest).replace(os.sep,"/"),
                            night=views[key][mode],daySmall=small.relative_to(dest).as_posix(),
                            nightSmall=views[key][mode+"Small"])
    return pairs


def publish(root, preset, tag):
    if not re.fullmatch(r"[a-zA-Z0-9_-]+",tag):
        raise ValueError("Invalid capture tag")
    dest=root/"review"
    previews=dest/"previews"
    previews.mkdir(parents=True,exist_ok=True)
    manifest={}
    report={}
    width,height=570,321
    summary=Image.new("RGB",(2*width+4,42+3*(height+4)-4),"#121a24")
    fontpath=Path(os.environ.get("WINDIR","C:/Windows"))/"Fonts/msyhbd.ttc"
    font=ImageFont.truetype(str(fontpath),20) if fontpath.exists() else ImageFont.load_default()
    for j,(name,pose) in enumerate(preset["cameras"].items()):
        manifest[name]=dict(label=pose["label"])
        report[name]={}
        ref=None
        for i,period in enumerate(("day","night")):
            folder=root/period/"runs"/f"{tag}-{name}"
            file,camera,rgb,check=verify(folder,period,pose,root/period)
            if ref is not None and not np.array_equal(camera,ref):
                raise ValueError(f"Camera mismatch at {name}")
            ref=camera
            report[name][period]=check
            manifest[name][period]=os.path.relpath(file,dest).replace(os.sep,"/")
            preview=previews/f"{period}-{name}.jpg"
            thumbnail(rgb.resize((1280,720),Image.Resampling.LANCZOS),preview,92)
            small=previews/f"{period}-{name}-small.jpg"
            thumbnail(rgb.resize((320,180),Image.Resampling.LANCZOS),small,85)
            manifest[name][period+"Small"]=small.relative_to(dest).as_posix()
            if not j:
                ImageDraw.Draw(summary).text((12+i*(width+4),7),("白天","夜景")[i],font=font,fill=("#ebf2fc","#ffcf87")[i])
            if j<3:
                summary.paste(rgb.resize((width,height),Image.Resampling.LANCZOS),(i*(width+4),42+j*(height+4)))
    thumbnail(summary,dest/"sixth-street.jpg")
    links=[]
    # Previous recordings stay on disk. Only link a clip from the same build.
    matches={}
    for mode in ("day","night"):
        meta=root/"results"/(mode+".json")
        clip=json.loads(meta.read_bytes()) if meta.exists() else {}
        matches[mode]=(clip.get("plan")==next(iter(report.values()))[mode]["plan"]
                       and clip.get("scene")==project.scene_digest(root/mode))
    matches["day-vs-night"]=all(matches.values())
    for key,label in (("day","白天漫游"),("night","夜景漫游"),("day-vs-night","昼夜同步")):
        if matches[key] and (root/"results"/(key+".mp4")).is_file():
            links.append(f'<a href="../results/{key}.mp4" target="_blank" rel="noopener">{label} ↗</a>')
    template=Path(__file__).with_name("gallery.html").read_text(encoding="utf-8")
    interior=detail_views(root,preset,tag,dest)
    edge_pairs=edge_views(root,dest,tag,manifest,interior)
    def page(data,revision,link,details=False):
        payload=json.dumps(data).replace("<","\\u003c")
        button=f'<a href="#" id="compare">{link}</a>' if link else ""
        extra='<a href="interior.html" id="interior">咖啡店内外</a>' if interior else ""
        if details:
            extra='<a href="index.html#coffee/night" id="street">返回街景</a>'
        if revision in ("edge-day","edge-night"):
            extra='<a href="#" id="scene-link">查看昼夜</a>'
        elif edge_pairs:
            extra+='<a href="edges.html" id="edge-link">暗部边缘对比</a>'
        return (template.replace("__MOVIES__"," ".join(links)).replace("__DATA__",payload)
                .replace("__DETAILS__",extra).replace("__EXTENT__","[1280,720]" if details else "[1920,1080]")
                .replace("__REVISION__",json.dumps(revision)).replace("__PAIR_LINK__",button))
    if edge_pairs:
        edge_report(dest,edge_pairs,thumbnail)
        for mode,filename,link in (("night","edges.html","切到白天"),("day","edges-day.html","切到夜景")):
            (dest/filename).write_text(page(edge_pairs[mode],"edge-"+mode,link),encoding="utf-8")
    if interior:
        room_sheet(dest,interior,thumbnail)
        (dest/"interior.html").write_text(page(interior,False,"",True),encoding="utf-8")
    old={name:root/"night/runs"/("street01-"+name) for name in manifest}
    available=tag!="street01" and all((d/"47-image.png").exists() for d in old.values())
    if available:
        previous={}
        preview=Image.new("RGB",summary.size,"#121a24")
        for i,k in enumerate(("原夜景","修正后")):
            ImageDraw.Draw(preview).text((12+i*(width+4),7),k,font=font,fill=("#ebf2fc","#ffcf87")[i])
        focus=["coffee","shop","ramen"]
        for name,folder in old.items():
            rgb=Image.open(folder/"47-image.png").convert("RGB")
            gpu=np.fromfile(folder/"47-image.bin","u1").reshape(1080,1920,4)
            if not np.array_equal(gpu[:,:,:3],np.asarray(rgb)):
                raise ValueError(f"Invalid original night image {name}")
            current=root/"night/runs"/(tag+"-"+name)
            if project.digest(folder/"parameters.bin")!=project.digest(current/"parameters.bin"):
                raise ValueError(f"Night comparison used different camera settings at {name}")
            small=previews/f"baseline-{name}-small.jpg"
            thumbnail(rgb.resize((320,180),Image.Resampling.LANCZOS),small,85)
            previous[name]=dict(manifest[name],day=os.path.relpath(folder/"47-image.png",dest).replace(os.sep,"/"),
                                daySmall=small.relative_to(dest).as_posix())
            if name in focus:
                y=42+focus.index(name)*(height+4)
                preview.paste(rgb.resize((width,height),Image.Resampling.LANCZOS),(0,y))
                with Image.open(current/"47-image.png") as im:
                    preview.paste(im.resize((width,height),Image.Resampling.LANCZOS),(width+4,y))
        thumbnail(preview,dest/"night-changes.jpg")
        lighting_report(root,tag,manifest)
        (dest/"lighting.html").write_text(page(previous,True,"昼夜对比"),encoding="utf-8")
    html=page(manifest,False,"夜景修正前后" if available else "")
    save(dest/"checks.json",report)
    (dest/"index.html").write_text(html,encoding="utf-8")
    print(dest/"index.html",flush=True)
