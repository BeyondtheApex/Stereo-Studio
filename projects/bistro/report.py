"""Generate a file:// dashboard, numeric evidence and compact comparison sheets."""
from pathlib import Path
import argparse
import json
import hashlib

from PIL import Image,ImageDraw
from accept import SHOTS,SWITCHES,MODES,MOTION,EXPERIMENTS,COSTS,ROUTE,check_run,read,dump,require,load_pixels
from bake import digest,program_digest,scene_digest
from fetch import BISTRO,AMD
import platform
import numpy as np
from metrics import compare,comparison,measure,temporal,stereo,toggle,timing,stats,rows,final,motion,binocular

def provenance(root):
    """Check the raw input bytes once, outside the launch and timing intervals."""
    files=read(root/BISTRO/"sha256.json")
    scene=read(root/"scene/scene.json")
    require({t["uri"].lower() for t in scene["textures"]}<={s.lower() for s in files},"Untracked DDS")
    for filename,expected in files.items():
        src=(root/BISTRO/filename).resolve()
        require(src.is_relative_to(root/BISTRO) and digest(src)==expected,"Changed source "+filename)
    for item in scene["files"]+read(root/"scene/lighting.json")["files"]:
        require(digest(root/"scene"/(item["name"]+".bin"))==item["sha256"],"Changed cache "+item["name"])
    return digest(root/BISTRO/"sha256.json")

def same_trial(source,path,feature):
    c=read(path/"input.json")
    fields=("frames","warmup","width","height","views","camera","phases","fps","fsr","jitter","planSha256")
    require(c["camera"]=="route" and all(c[k]==source[k] for k in fields),"Mismatched trial "+path.name)
    settings=read(Path(c["plan"]).with_name(Path(c["plan"]).name.replace(".ir.",".settings.")))
    expected=settings["full"] & ~(settings["flags"][feature] if c["disabled"] else 0)
    a=np.fromfile(source["parameters"],"<f4").reshape(c["frames"],-1)
    b=np.fromfile(path/"parameters.bin","<f4").reshape(c["frames"],-1)
    require(c["flags"]==expected and (b[:,14]==expected).all(),"Unexpected switch "+path.name)
    # Allow only the flags word to vary between optimization measurements.
    b[:,14]=a[:,14]
    require(np.array_equal(a,b),"Parameter drift "+path.name)

def compare_grid(root,mode):
    runs=root/"runs"
    trials=[]
    first=runs/f"grid-{mode}-1-on"
    stream=read(first/"input.json")
    for i,state in enumerate(("off","on","on","off")):
        path=runs/f"grid-{mode}-{i}-{state}"
        c=check_run(path)["config"]
        require(c["disabled"]==(["grid"] if state=="off" else []) and
                c["frames"]==990 and c["warmup"]==90,path)
        same_trial(stream,path,"grid")
        trial=timing(path)
        trials.append(dict(tag=path.name,state=state,gpu=trial["gpuMs"]))
    dispatch=runs/("grid-passes-"+mode)
    on=runs/("passes-"+mode)
    check=check_run(dispatch)["config"]
    require(check["steps"] and check["disabled"]==["grid"] and not check["capture"],dispatch)
    same_trial(read(on/"input.json"),dispatch,"grid")
    light={k:stats(rows(p)["lighting_main"]) for k,p in (("on",on),("off",dispatch))}
    src=runs/(mode+"-route")
    path=runs/("grid-images-"+mode)
    c=check_run(path)["config"]
    require(c["disabled"]==["grid"] and c["capture"]==[k+120 for k in ROUTE],path)
    same_trial(read(src/"input.json"),path,"grid")
    diffs={}
    for i in c["capture"]:
        error=np.abs(load_pixels(src,i).astype(np.int16)-load_pixels(path,i))
        diffs[str(i-120)]=dict(mae=float(error.mean()),max=int(error.max()),changed=int((error>0).any(-1).sum()))
    return dict(trials=trials,lighting=light,diffs=diffs)

def host_comparison(root,prefix):
    trials=[]
    for i,v in enumerate('ABBAABBA'):
        path=root/"runs"/(prefix+str(i)+v)
        if not (path/"run.json").exists():
            return None
        summary=read(path/"run.json")
        if not summary["config"].get("comparison"):
            return None
        c=summary["config"]
        if c["comparison"]!=digest(root/"build/bin/bistro.exe") and prefix=="graph-isolated" and v=="B":
            # A newly built host cannot inherit a previous host's savings.
            return None
        require(c["warmup"]==100 and c["frames"]==1300 and not c["capture"] and
                c["parametersSha256"]==digest(path/"parameters.bin") and
                c["planSha256"]==digest(Path(c["plan"])) and not summary["gpu"]["hostCopies"] and
                summary["gpu"]["guardDispatches"]==7800,path)
        trial=rows(path)
        trials.append(dict(variant=v,tag=path.name,executable=summary["config"]["comparison"],cpu=stats(trial["submitMs"]),gpu=stats(trial["gpuMs"]),
                           builds=summary["gpu"]["guardBuilds"],checks=summary["gpu"]["guardDispatches"]))
    return trials

def summarize(root):
    runs=root/"runs"
    assets=provenance(root)
    report={}
    perf={}
    repeats={}
    parameters={}
    validations={}
    provider={}
    for mode in MODES:
        path=runs/("perf-"+mode)
        run=check_run(path)
        valid=check_run(runs/("validate-"+mode))
        stamps=check_run(runs/("passes-"+mode))
        memory=check_run(runs/("memory-"+mode))
        c=run["config"]
        require((c["width"],c["height"],c["vr"],c["fsr"])==MODES[mode],mode)
        require(valid["config"]["validate"] and valid["config"]["cut"]==24,mode)
        require(c["warmup"]==120 and c["frames"]==1920 and c["camera"]=="route",mode)
        require(stamps["config"]["steps"] and memory["config"]["memory"],mode)
        require(stamps["config"]["parametersSha256"]==c["parametersSha256"],mode+" changed timing route")
        require(c["disabled"]==[] and c["rays"]==c["bounces"]==1,mode)
        require(run["adapter"]==valid["adapter"]==stamps["adapter"]==memory["adapter"],mode)
        require(c["planSha256"]==stamps["config"]["planSha256"]==memory["config"]["planSha256"],mode)
        require(c["planSha256"]==hashlib.sha256(Path(c["plan"]).read_bytes()).hexdigest(),mode)
        active=[line for line in (path/"player.log").read_text(errors="replace").splitlines()
                if line.startswith("FSR active ")]
        if active:
            provider[mode]=active
        validations[mode]=dict(errors=valid["errors"],warnings=valid["warnings"],resets=valid["external"]["resets"],
                               calls=valid["external"]["calls"],validationFrames=valid["config"]["frames"])
        perf[mode]=measure(root,mode)
        parameters[mode]=c["parametersSha256"]
        reverse=runs/("repeat-"+mode)
        rerun=check_run(reverse)
        require(rerun["adapter"]==run["adapter"] and rerun["driverVersion"]==run["driverVersion"],mode)
        for field in ("planSha256","parametersSha256","warmup","frames","fps","views","fsr","width","height","disabled"):
            require(c[field]==rerun["config"][field],f"Changed repetition {mode} {field}")
        repeats[mode]=timing(reverse)
    report.update(repeats=repeats,parameters=parameters)
    report.update(perf=perf,validation=validations,provider=provider,adapter=run["adapter"],driver=run["driverVersion"])
    report["hardware"]=read(root/"system.json") if (root/"system.json").exists() else {"cpu":platform.processor()}
    report["build"]={key:run[key] for key in ("arithmetic","apiVersion","multiviewLimit","timestampNs")}
    report["provenance"]=dict(asset=BISTRO,assetsSha256=assets,sdk=AMD,program=program_digest(),scene=scene_digest(root),
                               player=run["config"]["playerSha256"],python=platform.python_version())
    field=read(runs/"field/run.json")
    require(field["config"]["validate"] and not field["warnings"] and not field["errors"],"probe validation")
    require(digest(runs/"field/0-field.bin")==digest(root/"scene/field.bin"),"probe data mismatch")
    report["field"]=dict(gpu=stats(rows(runs/"field")["integrate"])["mean"],
                         bytes=(root/"scene/field.bin").stat().st_size,arithmetic=field["arithmetic"])
    report["jitter"]=read(runs/"jitter.json")
    report["resets"]=read(runs/"resets.json")
    for mode in MODES:
        standalone=runs/("reset-"+mode)
        transition=runs/("validate-"+mode)
        check_run(standalone)
        for i in (0,23):
            diff=np.abs(load_pixels(standalone,i).astype(np.int16)-load_pixels(transition,i+24))
            evidence=report["resets"][mode][str(i)]
            require(diff.mean()==evidence["mean"] and diff.max()==evidence["maximum"] and diff.mean()<.35,
                    mode+" changed reset capture")
    report["clearance"]=read(runs/"clearance/metrics.json")
    report["stereo"]={mode:[stereo(runs/("validate-"+mode),i) for i in (23,47)]
                      for mode in ("stereo","stereo-fsr")}
    report["shots"]={}
    for shot in SHOTS:
        for kind in ("native","layers","fsr"):
            check_run(runs/(kind+"-"+shot))
        evidence=comparison(root,shot)
        require(evidence["debugMAE"]<.05,shot+" instrumentation affected output")
        report["shots"][shot]=evidence
    report["toggles"]={}
    for name,shot in SWITCHES.items():
        c=check_run(runs/("off-"+name))["config"]
        require(c["disabled"]==[name] and c["camera"]==shot and
                c["planSha256"]==perf["native"]["plan"] and c["frames"]==96,name)
        report["toggles"][name]=toggle(root,name,shot)
    for mode in ("native","fsr"):
        cfg=check_run(runs/(mode+"-route"))["config"]
        require(cfg["parametersSha256"]==read(runs/("perf-"+mode)/"input.json")["parametersSha256"],"route mismatch")
        require(cfg["capture"]==[k+120 for k in ROUTE],mode)
    for index in MOTION:
        anchor=check_run(runs/f"anchor-{index}")["config"]
        require(anchor["frames"]==128 and anchor["disabled"]==["adaptive","reuse","weighted"],index)
    for name in EXPERIMENTS:
        require(check_run(runs/("route-no-"+name))["config"]["disabled"]==[name],name)
    for mode in ("stereo","stereo-fsr"):
        check_run(runs/(mode+"-street"))
    report["binocular"]={}
    for mode in ("stereo","stereo-fsr"):
        for name in ("pair-","track-"):
            cfg=check_run(runs/(name+mode))["config"]
            require(cfg["parametersSha256"]==parameters[mode] and cfg["warmup"]==120 and
                    cfg["debug"]==(name=="track-") and cfg["capture"]==[k+120 for k in MOTION],name+mode)
        report["binocular"][mode]=binocular(root,mode,MOTION)
    report["route"]=ROUTE
    report["motion"]=motion(root,MOTION)
    report["convergence"]={}
    for tag in ("native-converged","fsr-converged","third-bounce"):
        c=check_run(runs/tag)["config"]
        require(c["rays"]==3 and c["bounces"]==(3 if tag=="third-bounce" else 2),tag)
        ref=np.asarray(Image.open(root/"results/counter-cycles.png"))
        report["convergence"][tag]=compare(final(runs/tag),ref)
    for key in ("cull","grid"):
        require(report["toggles"][key]["maximum"]==0,key)
    report["temporal"]={}
    for name in ("still-native","still-fsr","door-native","door-fsr"):
        check_run(runs/name)
        report["temporal"][name]=temporal(runs/name)
    for name in ("off-denoise-single","on-denoise-single"):
        check_run(runs/name)
    baseline=final(runs/"native-terrace")
    report["filter"]={mode:compare(final(runs/(mode+"-denoise-single")),baseline) for mode in ("on","off")}
    # Holding the route, resolution, view count, plan and frame count fixed
    # across each comparison is more important than an impressive ratio.
    report["ab"]={}
    for feature in EXPERIMENTS:
        trials=[]
        stream=read(runs/f"ab-{feature}-1-on"/"input.json")
        for i,state in enumerate(("off","on","on","off")):
            path=runs/f"ab-{feature}-{i}-{state}"
            c=check_run(path)["config"]
            result=timing(path)
            require(c["disabled"]==([feature] if state=="off" else []),feature)
            require(result["plan"]==perf["native"]["plan"] and result["count"]==900,feature)
            same_trial(stream,path,feature)
            trials.append(dict(tag=path.name,state=state,gpu=result["gpuMs"],submit=result["submitMs"]))
        report["ab"][feature]=trials
    report["costs"]={}
    for feature in COSTS:
        pair={}
        for state in ("on","off"):
            path=runs/f"cost-{feature}-{state}"
            c=check_run(path)["config"]
            require(c["disabled"]==([feature] if state=="off" else []),feature)
            result=timing(path)
            require(result["plan"]==perf["fsr"]["plan"] and result["count"]==480,feature)
            same_trial(read(runs/f"cost-{feature}-on"/"input.json"),path,feature)
            pair[state]=result["gpuMs"]
        report["costs"][feature]=pair
    if (runs/"grid-images-fsr"/"run.json").is_file():
        report["grid"]={mode:compare_grid(root,mode) for mode in ("native","fsr")}
    report["guards"]=host_comparison(root,"guard-isolated")
    report["graph"]=host_comparison(root,"graph-isolated")
    if report["graph"] and report["guards"]:
        require(report["graph"][0]["executable"]==report["guards"][1]["executable"],"Mixed comparison players")
        signs=read(runs/"host-source/layers.json")
        require(all(digest(runs/f"host-image-{i}"/name)==sha for i in range(3)
                    for name,sha in signs.items()),"Geometry comparison layers changed")
        report["geometrySignatures"]=signs
    report["scene"]=read(root/"scene/scene.json")["stats"]
    report["package"]=read(root/"package/fsr/pass.json")
    for file in (report["package"]["library"],*report["package"]["dependencies"]):
        require(digest(root/"package/fsr"/file["file"])==file["sha256"],"Modified provider file "+file["file"])
    report["reference"]=read(root/"reference/ggx.json")
    report["references"]={shot:digest(root/"reference/ggx"/("native-"+shot+".npy")) for shot in SHOTS}
    report["movies"]={}
    for mode in ("native","fsr"):
        video=root/"results"/(mode+"-route.mp4")
        if video.exists() and video.with_suffix(".json").exists():
            m=read(video.with_suffix(".json"))
            require(m["plan"]==perf[mode]["plan"] and m["frames"]==1800 and
                    m["sha256"]==digest(video) and m["parameters"]==parameters[mode] and m["checkpoints"]==len(ROUTE),"stale "+mode+" video")
            from video import decode_check
            m["decoded"]=decode_check(root,mode,read(runs/(mode+"-route")/"input.json"))
            report["movies"][mode]=m
    require(report["filter"]["on"]["mae"]<report["filter"]["off"]["mae"],"filter increased single-frame error")
    for shot,e in report["shots"].items():
        require(e["reconstruction"]["ssim"]>.85,shot+" major reconstruction loss")
        require(e["native"]["ssim"]>.55,shot+" major reference regression")
    for mode in ("native","fsr"):
        require(report["temporal"]["still-"+mode]["std"]<2.,mode+" unstable static output")
    for index,q in report["motion"].items():
        require(q["deltaToNative"]["reuse"]["mae"]<.7,"stale local visibility on route "+index)
    return report

def sheets(root):
    out=root/"results"
    # Keep a portable side-by-side sheet as well as the full-size slider.
    w,h=640,360
    sheet=Image.new("RGB",(3*w,len(SHOTS)*h+38),"#121a22")
    pen=ImageDraw.Draw(sheet)
    for j,name in enumerate(["Native TAA   /   1920 x 1080","FSR 4.1.2   /   1280 x 720 to 1920 x 1080","Cycles   /   144 spp max"]):
        pen.text((j*w+12,8),name,fill="#b2e1d0",font_size=17)
    for i,name in enumerate(SHOTS):
        for j,path in enumerate((root/"runs"/("native-"+name)/"95-image.png",
                                 root/"runs"/("fsr-"+name)/"95-image.png",out/(name+"-cycles.png"))):
            with Image.open(path) as img:
                sheet.paste(img.resize((w,h),Image.Resampling.LANCZOS),(j*w,38+i*h))
    sheet.save(out/"comparison.jpg",quality=95,subsampling=0)
    keys=[("image","Final"),("base","Base color"),("normal","World normal"),("depth","Depth, log"),
          ("metallic","Metallic or proxy"),("roughness","Roughness"),("specular","F0, linear"),
          ("transmission","Nearest interface"),("noisy_main","Diffuse sample"),("glossy_main","Specular sample"),
          ("spatial_main","Filtered light"),("reactive_main","Reactive mask"),
          ("moments_main","Second moments"),("extra_main","Light cache   /   age, hits"),("composite_main","After glass")]
    layer=Image.new("RGB",(3*w,5*(h+30)),"#121a22")
    pen=ImageDraw.Draw(layer)
    for i,(name,label) in enumerate(keys):
        x=i%3*w
        y=i//3*(h+30)
        with Image.open(root/"runs/layers-counter"/("95-"+name+".png")) as img:
            layer.paste(img.resize((w,h),Image.Resampling.LANCZOS),(x,y+30))
        pen.text((x+10,y+4),label,fill="#b2e1d0",font_size=16)
    layer.save(out/"layers.jpg",quality=95,subsampling=0)

def publish(root):
    out=root/"results"
    out.mkdir(parents=True,exist_ok=True)
    data=summarize(root)
    notices=[
        "Amazon Lumberyard Bistro / NVIDIA ORCA / Niagara glTF "+BISTRO,
        "https://developer.nvidia.com/orca/amazon-lumberyard-bistro",
        "https://github.com/zeux/niagara_bistro/tree/"+BISTRO,
        (root/BISTRO/"LICENSE").read_text(encoding="utf8"),
        "AMD FidelityFX SDK 2.4.0 / https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/"+AMD,
        (root/AMD/"docs/license.md").read_text(encoding="utf-8-sig"),
        (root/AMD/"3rdpartynotice.md").read_text(encoding="utf-8-sig")]
    (out/"credits.txt").write_text("\n\n".join(notices),encoding="utf-8-sig")
    sheets(root)
    dump(out/"measurements.json",data)
    template=Path(__file__).with_name("dashboard.html").read_text(encoding="utf8")
    payload=json.dumps(data,ensure_ascii=False,allow_nan=False,separators=(",",":")).replace("<","\\u003c")
    (out/"index.html").write_text(template.replace("/*MEASUREMENTS*/null",payload),encoding="utf8")
    print(out/"index.html",flush=True)

if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root",type=Path)
    publish(parser.parse_args().root.resolve())
