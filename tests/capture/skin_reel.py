"""Measure an isolated surface variant, its authored mask, and their unstylized reference.

All three programs are re-staged locally with the same unfiltered surface path.
Any EXR change outside the mask or depth change is reported separately. Screen
effects have different spatial support and must be reviewed in the final reel.
"""
from __future__ import annotations
import argparse
import csv
import json
from pathlib import Path
import re

import numpy as np

from focus_reel import ROOT,EYES,table,save,camera,render,luma,laplacian,flat_depth,rms
from exposure_check import read,image,require,half_code
from filigree import stage
import surface_tracks as tracks


def isolate(source,folder):
    folder.mkdir()
    data=stage(source,folder)
    nodes=[n for n in data["nodes"] if n["op"] in ("skin","surface","shadow")]
    surface,=[n["id"] for n in nodes if n["op"]=="surface"]
    data["nodes"]=nodes+[dict(op=op,id=label,inputs=[surface])
                         for op,label in (("display","view"),("capture","material"))]
    dst=folder/"direct.ir.json"
    save(dst,data)
    return dst


def channel(part,k):
    return part.channels[k].pixels


def sample(a,b,m,semantic=False):
    z=channel(a,"Z")
    require(z.dtype==np.float32 and np.isfinite(z).all() and np.min(z)>0,"invalid axial depth")
    for other in (b,m):
        require(np.array_equal(z.view(np.uint32),channel(other,"Z").view(np.uint32)),"depth mismatch")
    weight=channel(m,"R").astype(np.float32)
    require(np.min(weight)>=0 and np.max(weight)<=1,"invalid skin mask")
    mask=(weight>.95)
    rim=(weight>0)&~mask
    empty=weight==0
    y0,y1=luma(a),luma(b)
    changed=np.zeros_like(empty)
    worst=0.
    for key in "RGB":
        u,v=channel(a,key),channel(b,key)
        changed|=np.abs(half_code(u)-half_code(v))>1
        worst=max(worst,float(np.abs(u[empty]-v[empty]).max(initial=0)))
    record=dict(selected=int(mask.sum()),partial=int(rim.sum()),outside=int(empty.sum()),
                outsideBeyondOneUlp=int((changed&empty).sum()),outsideMaxLinear=worst)
    if semantic:
        left,nail=(channel(m,k).astype(np.float32) for k in "GB")
        require(np.all((left>=0)&(left<=weight+.001)&(nail>=0)&(nail<=weight+.001)),
                "inconsistent hand coverage")
        for name,zone in (("leftHand",left),("rightHand",weight-left),("nail",nail)):
            region=zone>.95
            record[name+"Samples"]=int(region.sum())
            record[name+"Changed"]=int((region&changed).sum())
            if region.sum()>=8:
                record[name+"Rms"]=rms((y1-y0)[region])
    if mask.sum()>=50:
        delta=y1-y0
        q=delta[mask]
        record.update(meanClear=float(y0[mask].mean()),meanSkin=float(y1[mask].mean()),
                      deltaRms=rms(q),deltaP95=float(np.percentile(abs(q),95)))
        if not semantic:
            record.update(uvTexelsPerPixel=float(np.median(channel(m,"G")[mask])),
                          roughness=float(np.median(channel(m,"B")[mask])))
        interior=mask[1:-1,1:-1]&flat_depth(z)&mask[2:,1:-1]&mask[:-2,1:-1]&mask[1:-1,2:]&mask[1:-1,:-2]
        if interior.sum()>=50:
            record.update(detailClear=rms(laplacian(y0)[interior]),detailSkin=rms(laplacian(y1)[interior]))
    return record


def witness(rows,shots):
    """Locate both endpoints using exposure order, including sparse frame IDs."""
    worst=max(rows,key=lambda r:r["deltaPeak"])
    i=next(j for j,r in enumerate(shots) if r["frame"]==worst["frame"])
    stereo=worst["kind"]=="stereo"
    require(stereo or i>0,"temporal peak has no preceding capture")
    def at(j,prefix,eye):
        return dict(eye=eye,frame=shots[j]["frame"],seconds=shots[j]["timeSeconds"],
                    x=worst[prefix+"X"],y=worst[prefix+"Y"])
    return dict(delta=worst["deltaPeak"],pairs=worst["pairs"],
                start=at(i if stereo else i-1,"peakFrom","left" if stereo else worst["kind"]),
                end=at(i,"peakTo","right" if stereo else worst["kind"]))


def check_regions(totals,expected,unchanged):
    for name in expected:
        require(totals[name+"Changed"]>0 and totals[name+"Rms"] is not None,
                f"no confirmed material change on {name}")
    for name in unchanged:
        require(totals[name+"Rms"] is not None,f"missing control pixels on {name}")
        require(totals[name+"Changed"]==0,f"unexpected material change on {name}")


def inspect(src,out,frames,atlas=None,semantic=False,expected=(),unchanged=()):
    cameras=[camera(src/k) for k in ("base","skin","probe")]
    if atlas:
        cameras.append(camera(atlas))
    require(all(len(rows)==frames for _,rows,_ in cameras),"photo count mismatch")
    require(all(v==cameras[0][2] for _,_,v in cameras),"view mismatch")
    shots=cameras[0][1]
    require(all(a["frame"]<b["frame"] and a["timeSeconds"]<b["timeSeconds"]
                for a,b in zip(shots,shots[1:])),"exposure order mismatch")
    require(all("shutter" not in shot for _,rows,_ in cameras for shot in rows),
            "surface correspondences need instantaneous captures")
    evidence=[]
    matches=[]
    plates=[]
    previous={}
    prior_nails={}
    for i in range(frames):
        frameset=[]
        anchor=cameras[0][1][i]
        for take,rows,_ in cameras:
            r=rows[i]
            require(all(anchor[k]==r[k] for k in ("timing","frame","timeSeconds","version","width","height")),"time mismatch")
            frameset.append(read(image(take,r),r))
        current={}
        nails={}
        for side,parts in zip(EYES,zip(*(x.parts for x in frameset))):
            record=sample(*parts[:3],semantic)
            evidence.append(dict(frame=anchor["frame"],seconds=anchor["timeSeconds"],eye=side,**record))
            if atlas:
                a,b,m,uv=parts
                chart=tracks.decode(uv.channels,channel(m,"R"),channel(a,"Z"),luma(a),luma(b),
                                    view=cameras[0][2][anchor["frame"]],side=side)
                current[side]=chart
                if previous:
                    matches.append(dict(frame=anchor["frame"],seconds=anchor["timeSeconds"],kind=side,
                                        **tracks.pair(previous[side],chart,world_limit=.024)))
                if semantic:
                    nail=tracks.nail_chart(uv.channels,channel(m,"B"),channel(m,"G"),channel(a,"Z"),
                                           luma(a),luma(b),cameras[0][2][anchor["frame"]],side)
                    nails[side]=nail
                    if prior_nails:
                        plates.append(dict(frame=anchor["frame"],seconds=anchor["timeSeconds"],kind=side,
                                           **tracks.nail_pair(prior_nails[side],nail,.012)))
        if atlas:
            matches.append(dict(frame=anchor["frame"],seconds=anchor["timeSeconds"],kind="stereo",
                                **tracks.pair(current["left"],current["right"],world_limit=.001)))
            previous=current
            if semantic:
                plates.append(dict(frame=anchor["frame"],seconds=anchor["timeSeconds"],kind="stereo",
                                   **tracks.nail_pair(nails["left"],nails["right"],.001)))
                prior_nails=nails
    keys=list(dict.fromkeys(k for r in evidence for k in r))
    with (out/"skin.csv").open("x",encoding="utf8",newline="") as stream:
        csvout=csv.DictWriter(stream,keys)
        csvout.writeheader()
        csvout.writerows(evidence)
    totals={key:sum(r[key] for r in evidence) for key in ("selected","partial","outside","outsideBeyondOneUlp")}
    totals["outsideMaxLinear"]=max(r["outsideMaxLinear"] for r in evidence)
    detail=[] if semantic else ["uvTexelsPerPixel","roughness"]
    if semantic:
        for name in ("leftHand","rightHand","nail"):
            for suffix in ("Samples","Changed"):
                totals[name+suffix]=sum(r[name+suffix] for r in evidence)
            changes=[r[name+"Rms"] for r in evidence if name+"Rms" in r]
            totals[name+"Rms"]=float(np.median(changes)) if changes else None
    for key in ("meanClear","meanSkin","deltaRms","deltaP95","detailClear","detailSkin",*detail):
        values=[r[key] for r in evidence if key in r]
        require(len(values)>=frames,"insufficient paired "+key)
        totals[key]=float(np.median(values))
    for name in ("base","skin"):
        metrics=table(src/name/"metrics.csv")
        gpu=[float(r["surface_ms"]) for r in metrics if float(r["surface_ms"])>0.]
        if gpu:
            totals[name+"SurfaceMs"]=float(np.median(gpu))
    if atlas:
        with (out/"atlas.csv").open("x",encoding="utf8",newline="") as stream:
            csvout=csv.DictWriter(stream,list(dict.fromkeys(k for r in matches for k in r)))
            csvout.writeheader()
            csvout.writerows(matches)
        for kind in (*EYES,"stereo"):
            rows=[r for r in matches if r["kind"]==kind and "skinRms" in r]
            require(len(rows)>=(frames-1)*.5,"not enough atlas matches for "+kind)
            totals[kind+"Atlas"]=dict(rows=len(rows),pairs=sum(r["pairs"] for r in rows),peak=witness(rows,shots),
                unconfirmed=sum(r["unconfirmed"] for r in matches if r["kind"]==kind),
                **{key:float(np.median([r[key] for r in rows]))
                   for key in ("clearRms","skinRms","deltaP95","texelP95","distanceP95Mm")})
    if plates:
        with (out/"nails.csv").open("x",encoding="utf8",newline="") as stream:
            csvout=csv.DictWriter(stream,list(dict.fromkeys(k for r in plates for k in r)))
            csvout.writeheader()
            csvout.writerows(plates)
        for kind in (*EYES,"stereo"):
            rows=[r for r in plates if r["kind"]==kind and "skinRms" in r]
            if "nail" in expected:
                require(bool(rows),"no registered plate samples for "+kind)
            if rows:
                totals[kind+"Plates"]=dict(rows=len(rows),pairs=sum(r["pairs"] for r in rows),peak=witness(rows,shots),
                    **{key:float(np.median([r[key] for r in rows]))
                       for key in ("clearRms","skinRms","deltaP95","normUvP95","distanceP95Mm")})
    print(json.dumps(totals,indent=2))
    require(totals["deltaRms"]>1.e-6,"inactive shading")
    require(totals["outside"]>0,"no background coverage control")
    require(totals["outsideBeyondOneUlp"]==0,"change outside the mask")
    check_regions(totals,expected,unchanged)
    save(out/"proof.json",totals)


def main():
    p=argparse.ArgumentParser(description=__doc__)
    source=p.add_mutually_exclusive_group(required=True)
    source.add_argument("--player",type=Path)
    source.add_argument("--recheck",type=Path)
    p.add_argument("--out",required=True,type=Path)
    p.add_argument("--base",type=Path,default=ROOT/"creation/filigree-focus.ir.json")
    p.add_argument("--skin",type=Path,default=ROOT/"creation/filigree-skin.ir.json")
    p.add_argument("--probe",type=Path)
    p.add_argument("--atlas",type=Path,help="Optional compiled SkinAtlas program")
    p.add_argument("--atlas-pass",type=Path,
                   help="While rechecking, use an independently rendered matching atlas directory")
    p.add_argument("--semantic",action="store_true",help="Expect hand, left and nail masks from HandsProbe")
    p.add_argument("--require",action="append",choices=("leftHand","rightHand","nail"),default=[],
                   help="Require measured change on a labelled surface, may be repeated")
    p.add_argument("--unchanged",action="append",choices=("leftHand","rightHand","nail"),default=[],
                   help="Require a visible control region with no changes above one half-float ULP")
    p.add_argument("--start-seconds",type=float,help="Render the first surface pair at this clip time")
    p.add_argument("--size",default="960x540")
    p.add_argument("--frames",type=int,default=84)
    p.add_argument("--validate",action="store_true")
    args=p.parse_args()
    require(re.fullmatch(r"[1-9]\d{1,3}x[1-9]\d{1,3}",args.size),"invalid dimensions")
    require(2<=args.frames<=240,"need two to 240 frames")
    if args.player and not args.probe:
        p.error("--player requires --probe")
    if (args.require or args.unchanged) and not args.semantic:
        p.error("--require and --unchanged need --semantic")
    if set(args.require)&set(args.unchanged):
        p.error("a region cannot be both required and unchanged")
    if args.start_seconds is not None and (not args.player or not np.isfinite(args.start_seconds)
                                           or args.start_seconds<0.):
        p.error("--start-seconds needs --player and a finite nonnegative time")
    if args.recheck and (args.probe or args.atlas):
        p.error("probe programs are only used for rendering")
    if args.player and args.atlas_pass:
        p.error("--atlas-pass requires --recheck")
    args.integrated=False
    args.out=args.out.resolve()
    args.out.mkdir(parents=True,exist_ok=False)
    if args.player:
        args.player=args.player.resolve(strict=True)
        for name in (("base","skin","probe","atlas") if args.atlas else ("base","skin","probe")):
            ir=isolate(getattr(args,name).resolve(strict=True),args.out/(name+"-ir"))
            render(args,name,ir,args.frames,start_seconds=args.start_seconds)
    src=args.recheck or args.out
    atlas=args.atlas_pass or (src/"atlas" if (src/"atlas").is_dir() else None)
    inspect(src,args.out,args.frames,atlas,args.semantic,args.require,args.unchanged)


if __name__=="__main__":
    main()
