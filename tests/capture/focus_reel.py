"""Render a matched pair of stereo film strips, then measure them in scene-linear light.

Uses trusted local binaries, compiled TypeScript programs and source assets. The
depth channel always represents the anchor even for integrated exposures.
"""
from __future__ import annotations

import argparse
import csv
import hashlib
import json
import math
from pathlib import Path
import re
import subprocess

import numpy as np

from exposure_check import image,read,require
from filigree import stage

ROOT=Path(__file__).resolve().parents[2]
EYES=("left","right")


def table(path):
    with path.open(encoding="utf8",newline="") as f:
        return list(csv.DictReader(f))


def save(path,value):
    with path.open("x",encoding="utf8") as f:
        json.dump(value,f,indent=2,allow_nan=False)


def matrix(row,side):
    return np.array([[float(row[f"{side}_vp_{i}{j}"]) for j in range(4)] for i in range(4)])


def projection(vp,height):
    v,forward=vp[1,:3],vp[3,:3]
    require(np.isfinite(vp).all() and forward@forward>1.e-9,"invalid perspective matrix")
    v=v-forward*(v@forward)/(forward@forward)
    return .5*height*math.sqrt((v@v)/(forward@forward))


def mtf(freq):
    f=np.clip(freq,0,1)
    return 2/math.pi*(np.arccos(f)-f*np.sqrt(1-f*f))


def camera(folder):
    take,=folder.glob("take-*")
    shots=[json.loads(s) for s in (take/"manifest.jsonl").read_text(encoding="utf8").splitlines()]
    rows=table(folder/"views.csv")
    views={int(v["frame"]):v for v in rows}
    require(len(views)==len(rows) and list(views)==sorted(views),"duplicate or reordered camera views")
    require(all(r["status"]=="written" and r["eyes"]==list(EYES) and r["depthMeters"] and
                r["index"]==i and r["frame"] in views for i,r in enumerate(shots)),"incomplete take")
    return take,shots,views


def render(args,key,program,samples,size=None,start_seconds=None):
    folder=args.out/key
    folder.mkdir()
    ir=stage(program.resolve(strict=True),folder)
    sequence=ir.setdefault("sequence",{})
    for marker in sequence.get("markers",[]):
        marker.pop("capture",None)
    sequence.pop("photoHz",None)
    if not args.integrated or samples==1:
        sequence.pop("shutter",None)
    ir["output"].update(dng=False,preview=samples>1,exr=True)
    save(folder/"study.ir.json",ir)
    if start_seconds is None:
        start_seconds=1.3 if samples>1 else 2.05
    command=[args.player,"--program",folder/"study.ir.json","--headless","--exact","--size",size or args.size,
             "--fps","30" if args.integrated else "60","--time",str(start_seconds),
             "--frames",str(samples),"--rate","120","--capture",folder,"--photo-every","1","--depth",
             "--metrics",folder/"metrics.csv","--views",folder/"views.csv"]
    if samples>1:
        command+=["--sequence",folder/"display"]
    if args.validate:
        command+=["--validate"]
    with (folder/"render.log").open("xb") as out:
        result=subprocess.run(command,cwd=ROOT,stdout=out,stderr=subprocess.STDOUT,timeout=240)
    text=(folder/"render.log").read_text(encoding="utf8",errors="replace")
    require(result.returncode==0 and "Vulkan errors=0 warnings=0" in text,folder/"render.log")
    print(key,"rendered",samples,"pairs",flush=True)


def calibration(folder,pupil):
    take,shots,views=camera(folder)
    r,=shots
    view=views[r["frame"]]
    frame=read(image(take,r),r)
    result={}
    for side,part in zip(EYES,frame.parts):
        h,w=r["height"],r["width"]
        p=projection(matrix(view,side),h)
        d=.060/5.6
        c=part.channels
        if pupil:
            z=c["Z"].pixels.astype(float)
            expected=np.clip(.5*p*d*(1/z-1/float(view["focus_m"])),-.023*h,.023*h)
            gather=expected.reshape(h//2,2,w//2,2).min(axis=(1,3))
            target=gather.repeat(2,0).repeat(2,1)
            actual=c["R"].pixels.astype(float)-c["G"].pixels
            error=np.abs(target-actual)
            require(np.all(c["B"].pixels==EYES.index(side)),"eye routing")
            require(np.any(gather>0) and np.any(gather<0),"expected both blur signs")
            require(error.max()<.016,f"CoC mismatch {side} {error.max()} px")
            result[side]=dict(maxErrorPx=float(error.max()),minPx=float(target.min()),maxPx=float(target.max()))
        else:
            y,x=np.indices((h,w))
            signal=np.where(x<80,.5,np.where((x+np.where(y<80,0,y))%2,.875,.125))
            valid=(x>0)&(x<w-1)&(y>0)&(y<h-1)&(np.abs(x-80)>1)&(np.abs(y-80)>1)
            worst=0.
            for col,wavelength in zip("RGB",(610.,550.,460.)):
                q=wavelength*1.e-9*p/d
                contrast=np.where(y<80,mtf(q*.5),mtf(q*math.sqrt(.5)))
                target=(.5+(signal-.5)*contrast)*(1. if side=="left" else .5)
                actual=c[col].pixels.astype(float)
                require(np.array_equal(actual[x<77],target[x<77]),"unequal flat field")
                worst=max(worst,float(np.abs(target[valid]-actual[valid]).max()))
            require(worst<.0006,f"MTF mismatch {side} {worst}")
            result[side]=dict(maxLinearError=worst,greenAiryRadiusPx=1.22*550.e-9*p/d)
    return result


def luma(part):
    return sum(channel.pixels.astype(np.float32)*gain for channel,gain in
               zip((part.channels[k] for k in "RGB"),(.2126,.7152,.0722)))


def laplacian(y):
    return 4*y[1:-1,1:-1]-y[1:-1,:-2]-y[1:-1,2:]-y[2:,1:-1]-y[:-2,1:-1]


def rms(y):
    return float(np.sqrt(np.mean(y*y,dtype=np.float64)))


def flat_depth(z):
    core=z[1:-1,1:-1]
    return np.maximum.reduce([abs(v-core) for v in (z[1:-1,:-2],z[1:-1,2:],z[2:,1:-1],z[:-2,1:-1])])<.012


def eye_metrics(base,shot,z,view,side,pupil):
    h,w=z.shape
    p=projection(matrix(view,side),h)
    coc=np.abs(p*pupil*.5*(1/z[1:-1,1:-1]-1/float(view["focus_m"])))
    continuous=flat_depth(z)
    regions={"focused":continuous&(coc<=.5),"background":continuous&(coc>=2.)&
             (z[1:-1,1:-1]>float(view["focus_m"]))}
    result=dict(focalPx=p,airyGreenPx=1.22*550.e-9*p/pupil,
                sceneMeanRatio=float(shot.mean()/max(float(base.mean()),1.e-8)),
                linearDeltaRms=rms(shot-base),peakClear=float(base.max()),peakLens=float(shot.max()))
    a,b=laplacian(base),laplacian(shot)
    for name,mask in regions.items():
        result[name+"Samples"]=int(mask.sum())
        if mask.sum()>=50:
            result[name+"ClearRms"]=rms(a[mask])
            result[name+"LensRms"]=rms(b[mask])
    return result


def stereo_metrics(views,base,shot,z,pupil):
    """Reproject a regular grid of left-eye pixel centers into the right view."""
    h,w=z[0].shape
    near,far=float(views["near_m"]),float(views["far_m"])
    step=max(2,round(math.sqrt(w*h/40000)))
    y,x=np.mgrid[1:h-1:step,1:w-1:step].reshape(2,-1)
    depth=z[0][y,x].astype(float)
    ndc=far*(1-near/depth)/(far-near)
    clip=np.stack([(x+.5)*2/w-1,(y+.5)*2/h-1,ndc,np.ones_like(ndc)])
    transform=matrix(views,"right")@np.linalg.inv(matrix(views,"left"))
    ray=transform@clip
    d=ray[3]*depth
    u,v=(ray[0]/ray[3]+1)*(w/2)-.5,(ray[1]/ray[3]+1)*(h/2)-.5
    ix,iy=np.floor(u).astype(int),np.floor(v).astype(int)
    inside=(ix>=1)&(iy>=1)&(ix<w-2)&(iy<h-2)&(d>0)&flat_depth(z[0])[y-1,x-1]
    x,y,u,v,ix,iy,d=(t[inside] for t in (x,y,u,v,ix,iy,d))
    tx,ty=u-ix,v-iy
    def sample(r):
        return ((1.-ty)*((1.-tx)*r[iy,ix]+tx*r[iy,ix+1])
                +ty*((1.-tx)*r[iy+1,ix]+tx*r[iy+1,ix+1]))
    match=(np.abs(sample(z[1])-d)<.001)&flat_depth(z[1])[iy-1,ix-1]
    require(match.sum()>=128,"not enough depth-matched samples")
    def residual(pair):
        return (pair[0][y,x]-sample(pair[1]))[match]
    a,b=residual(base),residual(shot)
    result=dict(stereoSamples=int(match.sum()),verticalPxMax=float(np.abs(v-y)[match].max()),
                stereoClearRms=rms(a),stereoLensRms=rms(b),
                deltaMismatchP95=float(np.percentile(np.abs(b-a),95)))
    # A matched center can still see different surfaces inside the blur disk.
    # Probe eight directions in each eye. For the parallel stereo cameras in
    # this strip, an inverse-depth change of d moves a ray by P*IPD*d pixels.
    # A displaced boundary outside one eye's blur can influence the other.
    # This is a diagnostic partition, not a test of comfort or full coverage.
    x,y,ix,iy=(t[match] for t in (x,y,ix,iy))
    baseline=math.sqrt(sum((float(views["right_eye_"+c])-float(views["left_eye_"+c]))**2 for c in "xyz"))
    def footprint(depth,p,q,side):
        ppx=projection(matrix(views,side),h)
        scale=.5*ppx*pupil
        focus=float(views["focus_m"])
        z0=depth[q,p]
        radius=abs(scale*(1./z0-1./focus))
        # Radius plus two pixels for the half-size bilinear reconstruction.
        support=radius+2.
        mixed=(p<support)|(q<support)|(w-1-p<support)|(h-1-q<support)
        tolerance=.5/max(1.e-8,ppx*baseline)
        for u,v in ((0,1),(0,-1),(1,0),(-1,0),(1,1),(-1,1),(-1,-1),(1,-1)):
            for fraction in (.5,1.):
                r=np.rint(support*(fraction/math.hypot(u,v))).astype(int)
                tap=depth[np.clip(q+r*v,0,h-1),np.clip(p+r*u,0,w-1)]
                mixed|=abs(1./tap-1./z0)>=tolerance
        return radius,mixed
    radius,mixed=footprint(z[0],x,y,"left")
    mixed|=footprint(z[1],ix,iy,"right")[1]
    energy=np.square(b-a)
    for key,mask in (("Mixed",mixed),("Interior",~mixed),("Focused",~mixed&(radius<=.5)),
                     ("Background",~mixed&(radius>=2.)&(z[0][y,x]>float(views["focus_m"])))):
        name="stereo"+key
        result[name+"Samples"]=int(mask.sum())
        if mask.sum()>=50:
            result[name+"ClearRms"]=rms(a[mask])
            result[name+"LensRms"]=rms(b[mask])
            result[name+"DeltaShare"]=float(energy[mask].sum()/max(energy.sum(),1.e-30))
    return result


def sequence(folder):
    return {p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in (folder/"display").glob("*.png")}


def compare(args):
    roots=[(args.recheck or args.out)/k for k in ("clear","focus")]
    a,b=map(camera,roots)
    require(a[2]==b[2],"camera trajectories differ")
    frames=args.frames
    require(len(a[1])==len(b[1])==frames,"unexpected photo count")
    da,db=map(sequence,roots)
    require(da.keys()==db.keys() and len(da)==2*frames,"unexpected display count")
    rows=[]
    for i,(u,v) in enumerate(zip(a[1],b[1])):
        require(all(u.get(k)==v.get(k) for k in ("frame","timing","version","width","height","shutter",
                "sensor","gain","exposureEV","cfa","readNoise","blackLevel","whiteLevel")),
                f"mismatched sample {i}")
        require(("shutter" in v)==args.integrated,"unexpected exposure mode")
        lens=v["sensor"]
        pupil=.001*lens["focalLengthMm"]/lens["fNumber"]
        source=read(image(a[0],u),u,exposure=args.integrated)
        target=read(image(b[0],v),v,exposure=args.integrated)
        view=a[2][v["frame"]]
        names=("submission","frame","seconds")
        item=dict(zip(names,(i,v["frame"],v["timeSeconds"])))
        clear,lens,depth=[],[],[]
        for side,p,q in zip(EYES,source.parts,target.parts):
            for channel in ("Z","A"):
                require(np.array_equal(p.channels[channel].pixels,q.channels[channel].pixels),
                        f"mismatched {channel} at {i} {side}")
            z=p.channels["Z"].pixels
            require(np.isfinite(z).all() and np.min(z)>0,"invalid axial depth")
            clear.append(luma(p))
            lens.append(luma(q))
            depth.append(z)
            detail=eye_metrics(clear[-1],lens[-1],z,view,side,pupil)
            item.update({side+k[0].upper()+k[1:]:x for k,x in detail.items()})
        item.update(stereo_metrics(view,clear,lens,depth,pupil))
        rows.append(item)
    fields=list(dict.fromkeys(k for row in rows for k in row))
    with (args.out/"lens.csv").open("x",encoding="utf8",newline="") as f:
        writer=csv.DictWriter(f,fieldnames=fields)
        writer.writeheader()
        writer.writerows(rows)
    report=dict(photos=frames,integrated=args.integrated,displayChanged=sum(da[n]!=db[n] for n in da),
                rendered=len(a[2]),stereoSamples=sum(r["stereoSamples"] for r in rows))
    require(report["displayChanged"]>0,"objective absent from display")
    for key in ("verticalPxMax","stereoClearRms","stereoLensRms","deltaMismatchP95"):
        report[key]=float(max(r[key] for r in rows) if key=="verticalPxMax" else np.median([r[key] for r in rows]))
    for key in ("Mixed","Interior","Focused","Background"):
        name="stereo"+key
        report[name+"Samples"]=sum(r[name+"Samples"] for r in rows)
        for suffix in ("ClearRms","LensRms","DeltaShare"):
            k=name+suffix
            value=[r[k] for r in rows if k in r]
            if value:
                report[k]=float(np.median(value))
    for side in EYES:
        for region in ("Focused","Background"):
            prefix=side+region
            ratios=[r[prefix+"LensRms"]/r[prefix+"ClearRms"] for r in rows
                    if r.get(prefix+"ClearRms",0.)>1.e-5]
            require(len(ratios)>=frames*.5,f"missing texture for {prefix}")
            report[prefix+"Ratio"]=float(np.median(ratios))
        report[side+"MeanRatio"]=float(np.median([r[side+"SceneMeanRatio"] for r in rows]))
        report[side+"AiryGreenPx"]=[float(fn(r[side+"AiryGreenPx"] for r in rows)) for fn in (min,max)]
    return report


def main():
    p=argparse.ArgumentParser(description=__doc__)
    source=p.add_mutually_exclusive_group(required=True)
    source.add_argument("--player",type=Path)
    source.add_argument("--recheck",type=Path,help="Reanalyze existing strips without invoking the player")
    p.add_argument("--out",type=Path,required=True)
    p.add_argument("--focus",type=Path,default=ROOT/"creation/filigree-focus.ir.json")
    p.add_argument("--clear",type=Path)
    p.add_argument("--chart",type=Path)
    p.add_argument("--pupil",type=Path)
    p.add_argument("--size",default="640x360")
    p.add_argument("--integrated",action="store_true")
    p.add_argument("--validate",action="store_true")
    args=p.parse_args()
    require(re.fullmatch(r"[1-9]\d{1,3}x[1-9]\d{1,3}",args.size),"invalid dimensions")
    if args.player:
        if not args.clear:
            p.error("--player requires --clear")
        args.player=args.player.resolve(strict=True)
    elif args.clear or args.chart or args.pupil:
        p.error("programs may only be supplied with --player")
    args.out=args.out.resolve()
    args.out.mkdir(parents=True,exist_ok=False)
    args.frames=42 if args.integrated else 84
    extra={}
    for key,size in (("chart","319x181"),("pupil","640x360")):
        path=getattr(args,key)
        if path:
            render(args,key,path,1,size)
            extra[key]=calibration(args.out/key,key=="pupil")
    if args.player:
        for key in ("clear","focus"):
            render(args,key,getattr(args,key),args.frames)
    proof=compare(args)
    proof.update(extra)
    save(args.out/"proof.json",proof)
    print(json.dumps(proof,indent=2))


if __name__=="__main__":
    main()
