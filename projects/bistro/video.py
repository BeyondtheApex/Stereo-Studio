"""Encode an offline capture from an existing benchmark input. No timing data is reused."""
import argparse
from pathlib import Path
import hashlib
import json
import shutil
import subprocess
import tempfile

import imageio_ffmpeg
import numpy as np

def decode_check(root,mode,config):
    """Check actual decoded content at the same 13 locations as the raw captures."""
    source=root/"results"/(mode+"-route.mp4")
    numbers=[i-config["warmup"] for i in config["capture"]]
    select="+".join(f"eq(n,{i})" for i in numbers)
    cmd=[imageio_ffmpeg.get_ffmpeg_exe(),"-hide_banner","-loglevel","error","-nostdin",
         "-threads","4","-i",str(source),"-an","-vf",f"select='{select}',scale=in_color_matrix=bt709",
         "-fps_mode","passthrough","-pix_fmt","rgb24","-f","rawvideo","pipe:1"]
    stream=subprocess.run(cmd,stdout=subprocess.PIPE,check=True,timeout=180).stdout
    frames=np.frombuffer(stream,np.uint8).reshape(len(numbers),1080,1920,3)
    samples={}
    for i,rgb in zip(config["capture"],frames,strict=True):
        ref=np.fromfile(root/"runs"/(mode+"-route")/f"{i}-image.bin",np.uint8).reshape(1080,1920,4)
        delta=rgb.astype(np.float32)-ref[...,:3]
        y=delta@np.array([.2126,.7152,.0722],np.float32)
        # Catch range mistakes, a lost scene cut or a truncated/reordered stream.
        if abs(y).mean()>5. or abs(y.mean())>3. or abs(delta).mean()>7.:
            raise ValueError(f"Decoded video differs from RGB checkpoint {mode} {i}")
        samples[str(i-config["warmup"])]=dict(lumaMAE=float(abs(y).mean()),bias=float(y.mean()),rgbMAE=float(abs(delta).mean()))
    return dict(samples=samples,**{k:sum(s[k] for s in samples.values())/len(samples) for k in ("lumaMAE","bias","rgbMAE")})

def encode(root,mode):
    path=root/"runs"/(mode+"-route")
    c=json.loads((path/"input.json").read_bytes())
    if c["frames"]-c["warmup"]!=1800 or c["camera"]!="route" or c["vr"] or c["debug"]:
        raise ValueError("Expected a final mono route capture")
    from accept import check_run
    check_run(path)
    expected=hashlib.sha256(Path(c["plan"]).read_bytes()).hexdigest()
    if expected!=c["planSha256"]:
        raise ValueError("Stale plan")
    b=root/"results"
    b.mkdir(exist_ok=True)
    # The renderer is allowed to run ahead without stalling the encoder.
    # Use an isolated directory so a failed encode cannot overwrite samples.
    if shutil.disk_usage(root).free<18_000_000_000:
        raise OSError("The temporary RGBA stream needs at least 18 GB free")
    output=b/(mode+"-route.mp4")
    temp=b/(mode+"-route.part.mp4")
    ff=imageio_ffmpeg.get_ffmpeg_exe()
    captures=set(c["capture"])
    errors={}
    c.update(steps=False,validate=False,memory=False,capture=list(range(c["warmup"],c["frames"])))
    with tempfile.TemporaryDirectory(prefix="video-",dir=root) as folder:
        work=Path(folder)
        c["output"]=str(work)
        cfg=work/"input.json"
        cfg.write_text(json.dumps(c))
        with (b/(mode+"-route.log")).open("w") as log:
            subprocess.run([root/"build/bin/bistro.exe",cfg],cwd=work,stdout=log,
                           stderr=subprocess.STDOUT,timeout=600,check=True)
        r=json.loads((work/"run.json").read_bytes())
        if c["fsr"] and r["external"]["submitted"]!=c["frames"]:
            raise ValueError("Incomplete upscale sequence")
        cmd=[ff,"-hide_banner","-loglevel","error","-y","-f","rawvideo","-pix_fmt","rgba",
             "-s:v","1920x1080","-r","60","-i","pipe:0","-an","-c:v","libx264","-threads","8",
             "-vf","scale=out_color_matrix=bt709","-pix_fmt","yuv420p","-colorspace","bt709",
             "-color_primaries","bt709","-color_trc","iec61966-2-1","-preset","fast","-crf","15",
             "-movflags","+faststart",str(temp)]
        max_error=0.
        encoder=subprocess.Popen(cmd,stdin=subprocess.PIPE)
        try:
            for i in c["capture"]:
                data=(work/f"{i}-image.bin").read_bytes()
                if len(data)!=1920*1080*4:
                    raise ValueError("Truncated frame")
                if i in captures:
                    other=(path/f"{i}-image.bin").read_bytes()
                    err=np.abs(np.frombuffer(other,np.uint8).astype(np.int16)-np.frombuffer(data,np.uint8)).mean()
                    errors[str(i)]=float(err)
                    max_error=max(max_error,float(err))
                encoder.stdin.write(data)
        finally:
            encoder.stdin.close()
            result=encoder.wait()
        if result or max_error>.1:
            raise ValueError(f"Encoder failed or route changed {result}, {max_error}")
        frames,seconds=imageio_ffmpeg.count_frames_and_secs(str(temp))
        if frames!=1800 or abs(seconds-30)>.01:
            raise ValueError((frames,seconds))
        temp.replace(output)
        report=dict(frames=frames,seconds=seconds,checkpoints=len(captures),maxRawMeanError=max_error,
                    rawErrorBySubmission=errors,plan=expected,parameters=c["parametersSha256"],
                    sha256=hashlib.sha256(output.read_bytes()).hexdigest(),bytes=output.stat().st_size)
        output.with_suffix(".json").write_text(json.dumps(report,indent=2)+"\n")
        print(output,report,flush=True)

if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("root",type=Path)
    p.add_argument("--mode",choices=("fsr","native"),default="fsr")
    a=p.parse_args()
    encode(a.root.resolve(),a.mode)
