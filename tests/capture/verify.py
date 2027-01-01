"""Decode the regression images, or cross-check an actual camera take with external libraries."""
from __future__ import annotations

import argparse
from collections import Counter
import json
import os
from pathlib import Path
import struct
import subprocess
import zlib

os.environ.setdefault("OMP_NUM_THREADS","2")
import numpy as np
import OpenEXR
import rawpy
import tifffile

PRIMARIES=(.64,.33,.3,.6,.15,.06,.3127,.3290)
WIDTH,HEIGHT=160,96
COST_FIELDS=("admissionMs","copyMs","queueMs","writeMs","latencyMs")


def check(cond, message):
    if not cond:
        raise ValueError(str(message))


def fixture(eye):
    layer=int(eye=="right")
    y,x=np.mgrid[:HEIGHT,:WIDTH].astype(np.float32)
    rgb=np.stack(((x-16+8*layer)/128.,(y+3*layer)/64.,(x+y+2*layer)/128.,(x%8+1)/8.),axis=-1).astype(np.float16)
    z=1+x/64.+y/128.+layer*.5
    if layer==0:
        rgb[0,0]=[0,0,0,-0.]
        rgb[0,1,:3]=[2**-24,-65504.,65504.]
        z[0,0]=z[0,4]=0
    return rgb,z


def read_png(path,require_color=False):
    # A reference decoder for the writer's stated 8-bit unfiltered, non-interlaced PNG profile.
    raw=path.read_bytes()
    check(raw.startswith(b"\x89PNG\r\n\x1a\n"),"PNG magic")
    pos=8
    payload=[]
    srgb=False
    compat={b'gAMA':struct.pack('>I',45455),b'cHRM':struct.pack('>8I',31270,32900,64000,33000,30000,60000,15000,6000)}
    finished=False
    while pos<len(raw):
        n,tag=struct.unpack_from(">I4s",raw,pos)
        data=raw[pos+8:pos+8+n]
        crc=struct.unpack_from(">I",raw,pos+8+n)[0]
        check(zlib.crc32(tag+data)==crc,"PNG bad CRC")
        pos+=n+12
        if tag==b"IHDR":
            w,h,depth,mode,comp,filt,interlace=struct.unpack(">IIBBBBB",data)
            check((depth,mode,comp,filt,interlace)==(8,2,0,0,0),"PNG expected 8-bit RGB")
        elif tag==b"sRGB":
            check(not srgb and not payload and data==b"\x01","duplicate or invalid sRGB")
            srgb=data==b"\x01"
        elif tag in (b'gAMA',b'cHRM'):
            check(not payload and compat.pop(tag,None)==data,"duplicate or incorrect PNG color metadata")
        elif tag==b"IDAT":
            payload.append(data)
        elif tag==b"IEND":
            finished=True
            break
    check(srgb and finished and pos==len(raw),"PNG missing color profile, IEND or unexpected trailing bytes")
    if require_color:
        check(not compat,"PNG missing fallback color information")
    rows=np.frombuffer(zlib.decompress(b"".join(payload)),np.uint8).reshape(h,1+3*w)
    check(not np.any(rows[:,0]),"unsupported PNG filter")
    return rows[:,1:].reshape(h,w,3)


def journal(path:Path):
    events=[json.loads(s) for s in (path/"manifest.jsonl").read_text(encoding="utf-8").splitlines()]
    idx=0
    for row in events:
        check(row["index"]==idx,"gap in journal")
        idx+=row.get("count",1)
        if row["status"]=="gaps":
            check(row["count"]==row["dropped"]+row["invalid"],"gap totals")
        if row["status"]=="written":
            if any(key in row for key in COST_FIELDS[:3]):
                check(all(np.isfinite(row[key]) and row[key]>=0 for key in COST_FIELDS),"invalid capture costs")
                check(row["copyMs"]<=row["admissionMs"],"copy cannot exceed admission")
                check(abs(row["admissionMs"]+row["queueMs"]+row["writeMs"]-row["latencyMs"])<1.e-6,
                      "camera latency components disagree")
            folder=path/row["path"]
            check(folder.resolve().parent==path.resolve(),"invalid bundle location")
            check(json.loads((folder/"frame.json").read_text(encoding="utf-8"))==row,"sidecar mismatch")
            check({x.name for x in folder.iterdir()}==set(row["files"]+["frame.json"]),"incomplete output set")
            check(sum((folder/x).stat().st_size for x in row["files"])==row["imageBytes"],"byte count mismatch")
    check(not list(path.glob("*.pending")),"unpublished staging directory")
    return events


def compare_takes(actual:Path,reference:Path):
    """Compare publication metadata (excluding measured costs) and every complete image byte."""
    count=0
    total=0
    def stable(row):
        return {k:v for k,v in row.items() if k not in COST_FIELDS}
    left,right=journal(actual),journal(reference)
    check(len(left)==len(right),"different event counts")
    for a,b in zip(left,right):
        check(stable(a)==stable(b),f"different capture metadata at {a['index']}")
        if a["status"]!="written": continue
        for name in a["files"]:
            path=Path(a["path"])/name
            with (actual/path).open("rb") as received,(reference/path).open("rb") as expected:
                while True:
                    x=received.read(1024*1024)
                    y=expected.read(1024*1024)
                    check(x==y,f"different image bytes in {path}")
                    if not x: break
                    total+=len(x)
            count+=1
    check(count>0,"no images compared")
    print(f"exact {actual.name} vs {reference.name}: files={count}, bytes={total}")


# The independent decoder starts from unexposed scene RGB and the public DNG matrices.
def dng_metadata(page,m):
    sensor=m.get("sensor",{})
    response=np.asarray(sensor.get("response",np.eye(3)),np.float64).reshape(3,3)
    xyz_to_srgb=np.array([[3.2404542,-1.5371385,-.4985314],[-.9692660,1.8760108,.0415560],
                          [.0556434,-.2040259,1.0572252]])
    matrix=np.diag(m["gain"])@response
    neutral=np.sum(matrix,axis=1)
    def ratios(tag):
        r=np.array(page.tags[tag].value,np.float64).reshape(-1,2)
        return r[:,0]/r[:,1]
    np.testing.assert_allclose(ratios(50721).reshape(3,3),matrix@xyz_to_srgb/max(neutral),rtol=0,atol=5.01e-7)
    np.testing.assert_allclose(ratios(50728),neutral/max(neutral),rtol=0,atol=5.01e-7)
    check(page.tags[50778].value==21,"not a D65 camera")
    if sensor:
        check(sensor["model"]=="linear-rgb-v1","unexpected sensor model")
        for marker in (f'seed={m["seed"]}',f'shotNoise={int(sensor["shotNoise"])}'):
            check(marker in page.description,f"missing DNG description field {marker}")
    check((51041 in page.tags)==bool(sensor.get("shotNoise")),"unexpected NoiseProfile presence")
    if sensor.get("shotNoise"):
        expected=np.empty((3,2))
        expected[:,0]=np.array(m["gain"])/sensor["fullWellElectrons"]
        expected[:,1]=(m["readNoise"]/(m["whiteLevel"]-m["blackLevel"]))**2
        np.testing.assert_allclose(np.asarray(page.tags[51041].value).reshape(3,2),expected,rtol=1.e-12)
    exif=page.tags[34665].value if 34665 in page.tags else {}
    for tag,key in [("FNumber","fNumber"),("ExposureTime","exposureSeconds"),("FocalLength","focalLengthMm")]:
        check((tag in exif)==bool(sensor.get(key)),f"unexpected Exif {key} presence")
        if tag in exif:
            num,den=exif[tag]
            tol=max(5.01e-9,sensor[key]/8.e9) if tag=="ExposureTime" else 5.01e-5
            np.testing.assert_allclose(num/den,sensor[key],rtol=0,atol=tol)
    if sensor.get("iso"):
        check(exif["SensitivityType"]==3 and exif["ISOSpeed"]==sensor["iso"],"Exif ISO")
        check(exif["ISOSpeedRatings"]==min(sensor["iso"],65535),"Exif short ISO")
    else:
        check("ISOSpeed" not in exif and "ISOSpeedRatings" not in exif,"unmeasured ISO")
    if exif:
        check(exif["ExifVersion"]=="0232","Exif version")
    if "timing" in m:
        for key,value in m["timing"].items():
            if key=="sampleSeconds" and m["timeSeconds"]==value:
                continue
            check(f"{key}=" in page.description,f"missing DNG clock {key}")
            token=page.description.split(key+"=",1)[1].split(",",1)[0]
            check((int if key in ("physicsTick","predictedDisplayNs") else float)(token)==value,f"DNG clock {key}")
    return response


class Metrics:
    """Streaming aggregate over decoded image and depth samples, with no frame retention."""
    def __init__(self,source_exr=None):
        self.reference=OpenEXR.File(str(source_exr),separate_channels=True) if source_exr else None
        self.exact_bytes=0
        self.z_count=0
        self.z_valid=0
        self.z_min=np.inf
        self.z_max=0.
        self.n=0
        self.sum=0.
        self.sum2=0.

    def compare(self,master):
        check(master is not None and len(master.parts)==len(self.reference.parts),"EXR reference view count")
        for part,original in zip(master.parts,self.reference.parts):
            view=original.header["view"]
            check(part.header["view"]==view and part.channels.keys()==original.channels.keys(),
                  "view or planes differ from camera source")
            for name,reference in original.channels.items():
                expected=reference.pixels
                actual=part.channels[name].pixels
                check(actual.dtype==expected.dtype and actual.shape==expected.shape and
                      np.array_equal(actual.view(np.uint8),expected.view(np.uint8)),
                      f"EXR changed source bytes for {view}.{name}")
                self.exact_bytes+=expected.nbytes

    def depth(self,z):
        valid=z[z>0]
        self.z_count+=z.size
        self.z_valid+=valid.size
        if valid.size:
            self.z_min=min(self.z_min,float(valid.min()))
            self.z_max=max(self.z_max,float(valid.max()))

    def photons(self,row,channel,light,observed):
        # Compare against the mean and variance inferred solely from scene-linear input and
        # the programmed model. Exclude the saturation shoulders and small quantization steps.
        well=row["sensor"]["fullWellElectrons"]
        span=row["whiteLevel"]-row["blackLevel"]
        gain=row["gain"][channel]
        shot=np.sqrt(light/well)
        spread=np.hypot(shot*span*gain,row["readNoise"])
        signal=light*span*gain
        valid=((shot*span*gain>2)&(light+8*shot<1)&(signal+8*spread<span)&
               (signal+row["blackLevel"]>8*spread))
        residual=(observed[valid]-float(row["blackLevel"])-signal[valid])/np.sqrt(spread[valid]**2+1/12)
        self.n+=residual.size
        self.sum+=float(residual.sum())
        self.sum2+=float(np.square(residual).sum())

    def report(self,events,options):
        rows=[e for e in events if e["status"]=="written"]
        if options.pairs is not None or options.fps is not None:
            check(len(rows)==len(events) and all(r["layers"]==2 for r in rows),"missing stereo samples")
        if options.pairs is not None:
            check(len(rows)==options.pairs,"capture count")
        timing=[r.get("timing",{}) for r in rows]
        if options.fps is not None:
            check(options.fps>0 and np.isfinite(options.fps),"fps must be positive")
            stamps=np.array([t["sampleSeconds"] for t in timing])
            np.testing.assert_allclose(stamps-stamps[0],np.arange(len(rows))/options.fps,rtol=0,atol=1.e-8)
        if options.tick_step is not None:
            check(options.tick_step>0,"tick step must be positive")
            ticks=[t["physicsTick"] for t in timing]
            check(all(t==ticks[0]+i*options.tick_step for i,t in enumerate(ticks)),"physics tick cadence")
        summary={"written":len(rows),"imageBytes":sum(r["imageBytes"] for r in rows),
                 "depthSamples":self.z_count,"positiveDepth":self.z_valid,
                 "displayMeasured":sum("displaySeconds" in t for t in timing),
                 "displayPredicted":sum("predictedDisplayNs" in t for t in timing)}
        if self.reference:
            summary["exactSourceBytes"]=self.exact_bytes
        if self.z_valid:
            summary["depthRangeMetres"]=[self.z_min,self.z_max]
        if self.n:
            mean=self.sum/self.n
            variance=self.sum2/self.n-mean*mean
            summary["photonResidual"]={"samples":self.n,"mean":mean,"variance":variance}
        if options.photon_check:
            check(self.n>=10000,"insufficient unsaturated photon data for a variance check")
            check(abs(mean)<max(.015,7/np.sqrt(self.n)) and abs(variance-1)<max(.03,10/np.sqrt(self.n)),
                  f"photon residuals outside statistical bounds {summary['photonResidual']}")
        for key in COST_FIELDS:
            if key not in rows[0]: continue
            samples=[r[key] for r in rows]
            summary[key]={name:float(np.percentile(samples,q)) for name,q in [("p50",50),("p95",95),("max",100)]}
        print(json.dumps(summary,allow_nan=False))


def dng(path,m,source,metrics=None):
    with tifffile.TiffFile(path) as tf:
        page=tf.pages[0]
        check(page.bitspersample==16 and int(page.photometric)==32803,"expected 16-bit DNG CFA storage")
        check(tuple(page.tags[50706].value)==(1,4,0,0),"DNGVersion")
        check("Studio synthetic" in page.description,"missing synthetic marker")
        response=dng_metadata(page,m)
        codes=page.asarray()
    height,width=m["height"],m["width"]
    check(codes.shape==(height,width),"DNG dimensions")
    with rawpy.imread(str(path)) as raw:
        np.testing.assert_array_equal(raw.raw_image_visible,codes)
        check(raw.white_level==m["whiteLevel"],"LibRaw white level")
        check(raw.black_level_per_channel[:3]==[m["blackLevel"]]*3,"LibRaw black level")
        cfa=bytes(raw.color_desc[c] for c in raw.raw_pattern.ravel()).decode("ascii")
        check(cfa==m["cfa"],"Bayer order")
        processed=raw.postprocess(use_camera_wb=True,no_auto_bright=True,output_bps=16,gamma=(1,1))
        check(processed.shape==(height,width,3),"demosaic dimensions")
    check(np.max(codes)<=m["whiteLevel"],"above white level")
    if source is not None:
        sensor=m.get("sensor",{})
        well=sensor.get("fullWellElectrons",0.)
        span=m["whiteLevel"]-m["blackLevel"]
        for i,ch in enumerate(m["cfa"]):
            y,x=divmod(i,2)
            c="RGB".index(ch)
            pixels=source[y::2,x::2,:3].astype(np.float64)
            factors=response[c]*2.**m["exposureEV"]
            light=np.maximum(np.sum(pixels*factors,axis=2),0.)
            signal=np.minimum(1.,light) if well else light
            expected=np.floor(np.minimum(signal*m["gain"][c],1.)*span+.5)+m["blackLevel"]
            observed=codes[y::2,x::2]
            if sensor.get("shotNoise"):
                if metrics: metrics.photons(m,c,light,observed)
                # Conservative two-sided Poisson envelope. The flat-field fixture also checks
                # statistical moments, dark counts, independence and reproducibility.
                allowed=(10*np.sqrt(light*well)+32)*m["gain"][c]*span/well+3.5*m["readNoise"]+1.
                check(np.all(np.abs(observed-expected)<=allowed),"signal outside shot+read noise bounds")
            elif not m["readNoise"]:
                np.testing.assert_array_equal(observed,expected)
            else:
                check(np.max(np.abs(observed-expected))<=m["readNoise"]*3.5+1,"noise support")
    return codes


def image_set(folder,row,is_fixture,metrics=None):
    check(len(row["eyes"])==row["layers"],"wrong number of eyes")
    dims=row["height"],row["width"]
    exr_path=folder/"linear.exr"
    master=None
    samples=0
    if exr_path.exists():
        master=OpenEXR.File(str(exr_path),separate_channels=True)
        check(len(master.parts)==row["layers"],"wrong EXR part count")
    if metrics and metrics.reference:
        metrics.compare(master)
    for i,view in enumerate(row["eyes"]):
        source=None
        if master:
            part=master.parts[i]
            head=part.header
            check(head["name"]==view and head["view"]==view,"EXR view identity")
            np.testing.assert_allclose(head["chromaticities"],PRIMARIES,atol=1.e-6)
            if is_fixture or "colorInteropID" in head:
                check(head.get("colorInteropID")=="lin_rec709_scene","incorrect EXR colorInteropID")
            check(head["studioWorldVersion"]==str(row["version"]),"EXR world generation")
            check(head["studioFrameId"]==str(row["frame"]),"EXR frame")
            check(np.asarray(head["studioTimeSeconds"]).item()==row["timeSeconds"],"sample time")
            for key,value in row.get("timing",{}).items():
                attr="studio"+key[0].upper()+key[1:]
                if key in ("physicsTick","predictedDisplayNs"):
                    check(head[attr]==str(value),f"EXR {key} integer precision")
                else:
                    check(np.asarray(head[attr]).item()==value,f"EXR clock {key}")
            source=np.stack([part.channels[c].pixels for c in "RGBA"],axis=-1)
            check(source.shape==(*dims,4) and source.dtype=="float16" and np.all(np.isfinite(source)),"non-finite or incomplete EXR")
            check(("Z" in part.channels)==row["depthMeters"],"Z presence")
            if row["depthMeters"]:
                axial=part.channels["Z"].pixels
                check(axial.shape==dims and axial.dtype=="float32" and np.all(np.isfinite(axial))
                      and np.min(axial)>=0,"invalid EXR depth")
                if metrics: metrics.depth(axial)
            if is_fixture:
                rgba,depth=fixture(view)
                np.testing.assert_array_equal(source.view(np.uint16),rgba.view(np.uint16))
                if row["depthMeters"]:np.testing.assert_array_equal(part.channels["Z"].pixels,depth)
            samples+=source.size
        elif is_fixture:
            source=fixture(view)[0]
        if row["syntheticDng"]:
            codes=dng(folder/(view+".dng"),row,source,metrics)
            if is_fixture and row["readNoise"]:
                check(np.any(codes!=row["blackLevel"]),"missing sensor signal")
        png=folder/(view+".png")
        if png.exists():
            output=read_png(png,is_fixture)
            check(output.shape==(*dims,3),"PNG shape")
            if source is not None:
                x=np.clip(source[:,:,:3].astype(np.float64)*2.**row["exposureEV"],0,1)
                reference=np.floor(255*np.where(x<=.0031308,12.92*x,1.055*np.power(x,1/2.4)-.055)+.5).astype(np.uint8)
                np.testing.assert_array_equal(output,reference)
    return samples


def validate_take(path:Path,is_fixture=False,metrics=None):
    events=journal(path)
    samples=0
    for row in events:
        if row["status"]=="written":
            samples+=image_set(path/row["path"],row,is_fixture,metrics)
    check(any(e["status"]=="written" for e in events),"no complete frames")
    if is_fixture:
        check([e["frame"] for e in events]==[200,201,202,203,203,204],"missing physical samples")
        check([e["nonFiniteSamples"] for e in events]==[4,4,0,3,3,3],"bad value accounting")
        check([e["invalidDepth"] for e in events]==[1,1,0,0,0,0],"negative depth accounting")
        check((path/events[0]["path"]/"linear.exr").read_bytes()!=(path/events[1]["path"]/"linear.exr").read_bytes(),
              "EXR different IDs should be distinguishable")
        check((path/events[3]["path"]/"mono.dng").read_bytes()==(path/events[4]["path"]/"mono.dng").read_bytes(),
              "noise seed not reproducible")
        check({e["cfa"] for e in events}=={"RGGB","BGGR","GBRG","GRBG"},"missing CFA tests")
    print(f"{path.name}: {dict(Counter(e['status'] for e in events))}, verified half samples={samples}")
    return events


def run(args):
    result=subprocess.run([args[0],args[1]],text=True,capture_output=True,timeout=45)
    print(result.stdout,end="")
    if result.returncode:
        print(result.stderr)
        result.check_returncode()
    takes={k:Path(args[1])/v for k,v in (s.split("=",1) for s in result.stdout.splitlines() if "=take-" in s)}
    check(len(set(takes.values()))==6,"expected six distinct take directories")
    validate_take(takes["fixture"],True)
    invalid=journal(takes["invalid"])
    check(sum(e["status"]=="invalid" for e in invalid)==13 and invalid[-1]["status"]=="dropped","bad input audit")
    overloaded=journal(takes["realtime"])
    check(len(overloaded)<=257 and overloaded[0]["status"]=="cancelled","metadata bound")
    check(sum(e.get("count",1) for e in overloaded[1:])==1000,"missing shed submissions")
    check(any(e["status"]=="gaps" for e in overloaded),"gap coalescing missing")
    check(journal(takes["cancel"])[0]["status"]=="cancelled","cancelled job missing")
    recovered=validate_take(takes["recovery"],False)
    check(recovered[0]["status"]=="failed" and "overwrite" in recovered[0]["reason"],"overwrite refusal not logged")
    validate_take(takes["restart"])
    print("PASS independent OpenEXR, LibRaw/DNG, TIFF, PNG, Z, journal, slow disk, cancellation, exact replay and collision recovery")


if __name__=="__main__":
    ap=argparse.ArgumentParser(description=__doc__)
    mode=ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--run",nargs=2,metavar=("EXE","OUTDIR"))
    mode.add_argument("--take",type=Path,help="Verify an engine-generated take in place")
    ap.add_argument("--metrics",action="store_true",help="Inspect depth, latency and normalized photon residuals")
    ap.add_argument("--pairs",type=int,help="Require this number of complete stereo pairs and no gaps")
    ap.add_argument("--fps",type=float,help="Check exact sample cadence in Hz")
    ap.add_argument("--tick-step",type=int,help="Check constant physics ticks per sample")
    ap.add_argument("--compare-to",type=Path,help="Require identical take metadata (except costs) and image bytes")
    ap.add_argument("--source-exr",type=Path,help="Compare every published image plane against one source snapshot")
    ap.add_argument("--photon-check",action="store_true",help="Require enough unclipped data for a residual test")
    options=ap.parse_args()
    print("Versions",OpenEXR.__version__,rawpy.__version__,rawpy.libraw_version,tifffile.__version__)
    if options.run: run(options.run)
    elif any((options.metrics,options.pairs is not None,options.fps is not None,
              options.tick_step is not None,options.photon_check,options.source_exr)):
        aggregate=Metrics(options.source_exr)
        aggregate.report(validate_take(options.take,metrics=aggregate),options)
    else: validate_take(options.take)
    if options.compare_to:
        check(options.take is not None,"--compare-to requires --take")
        compare_takes(options.take,options.compare_to)
