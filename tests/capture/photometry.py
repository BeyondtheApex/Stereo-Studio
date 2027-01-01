"""Measure a stereo take in linear light, optionally against the unfiltered lens input.

No reference colour chart or threshold is inferred. The optional taps describe
the rendering graph's camera-only integer point-spread kernel in authoring order.
"""
from __future__ import annotations

import argparse
import json
import math
from pathlib import Path
import sys

import numpy as np
import tifffile

from exposure_check import half_code, image, read, require
from verify import dng_metadata, journal


def kernel(taps):
    require(0<len(taps)<=64, "need 1..64 lens taps")
    normalized=[]
    total=0.
    for dx,dy,w in taps:
        require(math.isfinite(w) and w>=0 and all(abs(i)<=8192 and int(i)==i for i in (dx,dy)),
                "tap needs integer pixel offsets and a nonnegative finite weight")
        total+=w
    require(total>0 and math.isfinite(total), "invalid total weight")
    for dx,dy,w in taps:
        if w:
            amount=np.float32(w/total)
            require(amount>=np.finfo(np.float32).tiny, "weight is too small")
            normalized.append((int(dx),int(dy),amount))
    return normalized


def convolve(rgb,taps):
    """Keep the graph's float32 multiplication and addition order."""
    h,w=rgb.shape[:2]
    y,x=np.arange(h),np.arange(w)
    result=np.zeros_like(rgb,dtype=np.float32)
    for dx,dy,weight in taps:
        rows,cols=np.clip(y+dy,0,h-1),np.clip(x+dx,0,w-1)
        sample=rgb[rows[:,None],cols]
        result+=np.multiply(sample,weight,dtype=np.float32)
    return result


def lens_metrics(actual,reference,taps):
    expected=convolve(reference,taps)
    with np.errstate(under="ignore",over="ignore"):
        nearest=expected.astype(np.float16)
        require(np.isfinite(nearest).all(),"predicted image is outside the finite half range")
        toward=np.where(np.abs(nearest)>np.abs(expected),np.nextafter(nearest,np.float16(0)),nearest)
    ulp=half_code(actual)-half_code(nearest)
    peak=np.unravel_index(np.argmax(np.abs(ulp)),ulp.shape)
    return dict(values=ulp.size,changed=int(np.count_nonzero(reference!=actual)),
                belowNearest=int(np.count_nonzero(ulp<0)),aboveNearest=int(np.count_nonzero(ulp>0)),
                differentFromTowardZero=int(np.count_nonzero(actual!=toward)),
                maxHalfUlp=int(np.max(np.abs(ulp))),meanSignedError=float(np.mean(actual-expected,dtype=np.float64)),
                worst=dict(x=int(peak[1]),y=int(peak[0]),channel="RGB"[peak[2]],
                           ulp=int(ulp[peak])) if np.any(ulp) else None)


def measure_region(rgb):
    pixels=rgb.astype(np.float64)
    y=pixels@np.array([.2126,.7152,.0722])
    d=(4*y[1:-1,1:-1]-y[2:,1:-1]-y[:-2,1:-1]-y[1:-1,2:]-y[1:-1,:-2])
    return dict(linearRGBMean=pixels.mean(axis=(0,1)).tolist(),peakLinear=float(pixels.max()),
                valuesOverOne=int(np.count_nonzero(rgb>1)),valuesNegative=int(np.count_nonzero(rgb<0)),
                lumaLaplacianRms=float(np.sqrt(np.mean(d*d))) if d.size else None)


def paired(actual,control):
    for field in ("index","timeSeconds","height","width","eyes","layers","timing","shutter","version","frame",
                  "depthMeters","source"):
        require(actual.get(field)==control.get(field), f'control {actual["index"]} differs in {field}')


def read_take(path):
    rows=journal(path)
    require(rows and all(row["status"]=="written" for row in rows),f"{path}: empty or incomplete take")
    return rows


def planes(path,row):
    master=read(image(path,row),row,exposure="shutter" in row)
    for part in master.parts:
        require(part.header["studioFrameId"]==str(row["frame"]) and
                part.header["studioWorldVersion"]==str(row["version"]), "invalid EXR version or frame")
        require(("Z" in part.channels)==row["depthMeters"], "wrong depth metadata")
    return master


def compare_depth(a,b):
    if "Z" not in a.channels:
        return None
    p,q=(part.channels["Z"].pixels for part in (a,b))
    require(p.dtype==q.dtype==np.float32 and p.shape==q.shape,"control Z type or dimensions")
    require(np.isfinite(p).all() and np.isfinite(q).all(),"non-finite control Z")
    require(np.array_equal(p.view(np.uint32),q.view(np.uint32)),"control depth changed")
    return p.size

def sensor_sites(rgb,row,response):
    """Evaluate each site at its own source pixel, before exposure and noise."""
    h,w=rgb.shape[:2]
    gain=np.asarray(row["gain"],dtype=np.float64)
    require(gain.shape==(3,) and np.all(np.isfinite(gain)) and np.min(gain)>=0,"invalid sensor gain")
    require(row["cfa"] in ("RGGB","GRBG","GBRG","BGGR"),"invalid CFA pattern")
    require(response.shape==(3,3) and np.isfinite(response).all(),"invalid sensor matrix")
    charged=np.zeros((h,w),dtype=np.float64)
    ch_gain=np.empty((h,w),dtype=np.float64)
    for index,colour in enumerate(row["cfa"]):
        y,x=divmod(index,2)
        c="RGB".index(colour)
        charged[y::2,x::2]=np.maximum(rgb[y::2,x::2]@response[c],0.)
        ch_gain[y::2,x::2]=gain[c]
    return charged,ch_gain


def highlight_guide(charged,ch_gain,row,percentile):
    """Noiseless EV limits. The peak margin describes the worse of well and ADC."""
    well=row.get("sensor",{}).get("fullWellElectrons",0.)
    limit=charged*(np.maximum(ch_gain,1.) if well else ch_gain)
    peak=float(np.percentile(limit,percentile))
    y,x=np.unravel_index(np.argmax(limit),limit.shape)
    ceiling=-math.log2(float(limit[y,x])) if limit[y,x]>0. else None
    return dict(evForPercentileAtLimit=-math.log2(peak) if peak>0 else None,
                evForPeakAtLimit=ceiling,
                peakMarginEV=None if ceiling is None else ceiling-row["exposureEV"],
                predictedAtEitherLimit=int(np.count_nonzero(limit>=2.**-row["exposureEV"])),
                peakSite=None if ceiling is None else dict(x=int(x),y=int(y),
                    channel=row["cfa"][2*(y%2)+x%2],
                    limit="well" if well and ch_gain[y,x]<1 else
                        "well+adc" if well and ch_gain[y,x]==1 else "adc"))


def exposure_guide(rgb,row,percentile=99.9):
    response=np.asarray(row.get("sensor",{}).get("response",np.eye(3)),dtype=np.float64).reshape(3,3)
    return highlight_guide(*sensor_sites(rgb,row,response),row,percentile)


def assess_margin(summary,minimum):
    """Report the least headroom in the strip, including time and eye."""
    measured=[]
    for v in summary["views"]:
        item=v.get("forecast",v.get("sensor"))
        if item is None:
            require(minimum is None,"no gain and CFA metadata for the requested peak margin")
            continue
        if item["peakMarginEV"] is not None:
            measured.append(dict(index=v["index"],frame=v["frame"],seconds=v["seconds"],eye=v["eye"],
                                 marginEV=item["peakMarginEV"],site=item["peakSite"]))
    worst=min(measured,key=lambda x:x["marginEV"],default=None)
    summary["worstPeak"]=worst
    if minimum is not None:
        require(worst is not None,"no positive signal from which to estimate a peak margin")
        summary["requiredMarginEV"]=minimum
        return worst["marginEV"]>=minimum
    return True


def sensor_metrics(rgb,raw,row,response,percentile):
    h,w=raw.shape
    require(rgb.shape==(h,w,3) and raw.dtype==np.uint16,"wrong CFA extent or precision")
    black,white=row["blackLevel"],row["whiteLevel"]
    scale=white-black
    require(scale>0 and int(raw.max())<=white,"invalid raw code range")
    gain=np.asarray(row["gain"],dtype=np.float64)
    ev=row["exposureEV"]
    well=row.get("sensor",{}).get("fullWellElectrons",0.)
    charged,ch_gain=sensor_sites(rgb,row,response)
    guide=highlight_guide(charged,ch_gain,row,percentile)
    charged*=2.**ev
    signal=(np.minimum(charged,1.) if well else charged)*ch_gain
    predicted=np.minimum(1.,signal)*scale+black
    clean_code=np.floor(predicted+.5)
    delta=raw.astype(np.float64)-clean_code
    unclipped=(signal<1)&(charged<1 if well else True)
    errors=delta[unclipped]
    result=dict(samples=h*w,codeAtWhite=int(np.count_nonzero(raw==white)),
                codeAtOrBelowBlack=int(np.count_nonzero(raw<=black)),
                predictedAtFullWell=int(np.count_nonzero(charged>=1)) if well else None,
                predictedAtAdcLimit=int(np.count_nonzero(signal>=1)),
                **guide,
                unclippedSamples=errors.size,
                meanDeltaCodes=float(errors.mean()) if errors.size else None,
                rmsDeltaCodes=float(np.sqrt(np.mean(errors**2))) if errors.size else None,
                maxAbsDeltaCodes=int(np.max(np.abs(delta))))
    if not row.get("sensor",{}).get("shotNoise") and not row["readNoise"]:
        require(result["maxAbsDeltaCodes"]==0,"noise-free DNG differs from quantized EXR prediction")
    # A 2x2 Bayer cell gives one red, one blue and two green samples.
    # Their positions differ: keep that spatial colour residual separate
    # from the per-site sensor residual above. No demosaicer is assumed.
    hh,ww=h//2,w//2
    valid=unclipped[:hh*2,:ww*2].reshape(hh,2,ww,2).all(axis=(1,3))
    result["unclippedCells"]=int(valid.sum())
    if valid.any():
        camera=np.zeros((hh,ww,3),dtype=np.float64)
        for i,name in enumerate(row["cfa"]):
            y,x=divmod(i,2)
            v=raw[y:2*hh:2,x:2*ww:2].astype(np.float64)
            camera[:,:,"RGB".index(name)]+=(v-black)/(scale*(2 if name=="G" else 1))
        inverse=np.linalg.inv(np.diag(gain)@response)
        recovered=(camera[valid]@inverse.T)*2.**(-ev)
        original=rgb[:hh*2,:ww*2].reshape(hh,2,ww,2,3).mean(axis=(1,3),dtype=np.float64)[valid]
        diff=recovered-original
        result["linearCellMeanError"]=diff.mean(axis=0).tolist()
        result["linearCellAbsP95"]=np.percentile(np.abs(diff),95,axis=0).tolist()
    return result

def run(args):
    rows=read_take(args.take)
    controls=read_take(args.control) if args.control else None
    taps=kernel(args.tap or [(0,0,1)])
    if controls:
        require(len(rows)==len(controls),"reference take count differs")
    outcomes=[]
    for index,row in enumerate(rows):
        if controls:
            paired(row,controls[index])
            unfiltered=planes(args.control,controls[index])
        master=planes(args.take,row)
        for eye,part in enumerate(master.parts):
            view=row["eyes"][eye]
            result=dict(index=index,frame=row["frame"],seconds=row["timeSeconds"],eye=view,
                        exposureEV=row["exposureEV"])
            def rgb(p):
                return np.stack([p.channels[c].pixels for c in "RGB"],axis=-1)
            actual=rgb(part)
            result["frameMetrics"]=measure_region(actual)
            if args.region:
                x,y,w,h=args.region
                require(min(x,y)>=0 and min(w,h)>=3 and x+w<=row["width"] and y+h<=row["height"],
                        "region requires at least 3x3 samples inside the image")
                target=np.s_[y:y+h,x:x+w]
                result["regionMetrics"]=measure_region(actual[target])
            if controls:
                other=unfiltered.parts[eye]
                result["matchingDepthSamples"]=compare_depth(part,other)
                source=rgb(other)
                result["lens"]=lens_metrics(actual,source,taps)
                if args.region:
                    result["controlRegionMetrics"]=measure_region(source[target])
            if view+".dng" in row["files"]:
                with tifffile.TiffFile(args.take/row["path"]/(view+".dng")) as document:
                    page=document.pages[0]
                    response=dng_metadata(page,row)
                    result["sensor"]=sensor_metrics(actual,page.asarray(),row,response,args.percentile)
            elif "cfa" in row and "gain" in row:
                result["forecast"]=exposure_guide(actual,row,args.percentile)
            outcomes.append(result)
    result=dict(views=outcomes,region=args.region,percentile=args.percentile)
    if controls:
        for field in ("values","changed","belowNearest","aboveNearest","differentFromTowardZero"):
            result[field]=sum(v["lens"][field] for v in outcomes)
        result["maxHalfUlp"]=max(v["lens"]["maxHalfUlp"] for v in outcomes)
        result["limitHalfUlp"]=args.half_limit
    return result


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--take",type=Path,required=True)
    p.add_argument("--region",nargs=4,type=int,metavar=("X","Y","W","H"))
    p.add_argument("--percentile",type=float,default=99.9,help="Exposure guide percentile, per-eye CFA sites")
    p.add_argument("--require-margin",type=float,metavar="EV",
                   help="Fail if any eye has less headroom to noiseless full well or ADC clipping")
    p.add_argument("--control",type=Path,help="Unfiltered EXR take with identical timing, shutter and depth")
    p.add_argument("--tap",type=float,nargs=3,action="append",metavar=("DX","DY","WEIGHT"))
    p.add_argument("--half-limit",type=int,help="Fail if any RGB sample differs by more half steps")
    args=p.parse_args()
    if not 0<args.percentile<=100:
        p.error("--percentile must be in (0,100]")
    if (args.tap or args.half_limit is not None) and not args.control:
        p.error("--tap and --half-limit need --control")
    if args.half_limit is not None and args.half_limit<0:
        p.error("--half-limit must be nonnegative")
    if args.require_margin is not None and not math.isfinite(args.require_margin):
        p.error("--require-margin must be finite")
    summary=run(args)
    margin_ok=assess_margin(summary,args.require_margin)
    print(json.dumps(summary,allow_nan=False))
    return int(not margin_ok or (args.half_limit is not None and summary["maxHalfUlp"]>args.half_limit))


if __name__=="__main__":
    try:
        sys.exit(main())
    except (OSError,RuntimeError,IndexError,KeyError,TypeError,ValueError,OverflowError,AssertionError,np.linalg.LinAlgError) as exc:
        print(f"photometry: {exc}",file=sys.stderr)
        sys.exit(2)
