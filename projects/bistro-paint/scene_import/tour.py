"""Render a short continuous camera move. No screen interpolation or audio."""
import json
import shutil
import subprocess
import tempfile
from pathlib import Path

import imageio_ffmpeg
import numpy as np

from movie import encoder, check_movie
import project
from scene_import.player import play
from scene_import.lighting import prepare_plan
from scene_import.scene import save


def verify(video, folder, frames, warmup):
    check_movie(video,frames)
    samples=np.linspace(0,frames-1,9,dtype=int)
    select="+".join(f"eq(n\\,{i})" for i in samples)
    rgb=subprocess.check_output([imageio_ffmpeg.get_ffmpeg_exe(),"-v","error","-i",str(video),"-an",
               "-vf","select="+select,"-fps_mode","passthrough","-pix_fmt","rgb24","-f","rawvideo","pipe:1"])
    pixels=np.frombuffer(rgb,"u1").reshape(len(samples),1080,1920,3)
    errors=[]
    for i,f in enumerate(samples):
        ref=np.fromfile(folder/f"{f+warmup}-image.bin","u1").reshape(1080,1920,4)[:,:,:3]
        y=(ref.astype("f4")-pixels[i])@np.float32([.2126,.7152,.0722])
        errors.append(round(float(np.abs(y).mean()),4))
    if max(errors)>6:
        raise ValueError(f"Encoded video diverges from GPU readback {errors}")
    return errors


def record(root, source, preset, period, frames=720):
    ff=imageio_ffmpeg.get_ffmpeg_exe()
    cache=root/period
    plan=prepare_plan(cache,period=="night",1920,1080)
    results=root/"results"
    results.mkdir(exist_ok=True)
    target=results/(period+".mp4")
    warmup=32
    if shutil.disk_usage(cache).free < frames*1920*1080*4 + 2_000_000_000:
        raise OSError("Insufficient temporary space for the route")
    with tempfile.TemporaryDirectory(dir=cache,prefix="travel-") as temp:
        stage=Path(temp)
        play(cache,source,plan,"walk",preset["route"],frames=frames,warmup=warmup,
             captures=range(frames),validate=False,output=stage,exposure=preset["exposure"][period],decode=False)
        tmp=stage/"movie.mp4"
        inputs=[ff,"-v","error","-f","rawvideo","-pix_fmt","rgba","-s:v","1920x1080",
                "-framerate","60","-i","pipe:0","-vf","scale=out_color_matrix=bt709"]
        with subprocess.Popen([*inputs,*encoder(),str(tmp)],stdin=subprocess.PIPE) as proc:
            try:
                for i in range(warmup,warmup+frames):
                    data=(stage/f"{i}-image.bin").read_bytes()
                    if len(data)!=1920*1080*4:
                        raise ValueError("Truncated GPU frame")
                    proc.stdin.write(data)
            finally:
                proc.stdin.close()
        if proc.returncode:
            raise RuntimeError("FFmpeg encode failed")
        errors=verify(tmp,stage,frames,warmup)
        tmp.replace(target)
        cfg=json.loads((stage/"input.json").read_bytes())
        for name in ("frames.csv","parameters.bin","pose.json","player.log","run.json"):
            shutil.copy2(stage/name,results/(period+"-"+name))
        save(target.with_suffix(".json"),dict(sha256=project.digest(target),plan=cfg["planSha256"],
             frames=frames,warmup=warmup,fps=60,exposure=cfg["exposure"],lumaMAE=errors,
             parameters=cfg["parametersSha256"],scene=cfg["sceneDigests"]))
    print(target,"decoded Y MAE",round(float(np.mean(errors)),3),flush=True)


def pair(root):
    results=root/"results"
    a,b=[results/(k+".mp4") for k in ("day","night")]
    meta=[json.loads(f.with_suffix(".json").read_bytes()) for f in (a,b)]
    for file,info in zip((a,b),meta):
        if info["sha256"]!=project.digest(file):
            raise ValueError(f"Stale export {file.name}")
    if meta[0]["frames"]!=meta[1]["frames"]:
        raise ValueError("Inconsistent durations")
    frames=meta[0]["frames"]
    x,y=[np.fromfile(results/(k+"-parameters.bin"),"<f4").reshape(-1,14,4) for k in ("day","night")]
    for data,info in zip((x,y),meta):
        if data.shape[0]!=frames+info["warmup"]:
            raise ValueError("Missing frame parameters")
        data[:,3,3]=0  # Exposure and directional key differ between the two rigs.
        data[:,4]=0
    if not np.array_equal(x,y):
        raise ValueError("Camera paths differ")
    with tempfile.TemporaryDirectory(dir=results,prefix="pair-") as temp:
        out=Path(temp)/"both.mp4"
        filters=("[0:v]scale=1280:720:flags=lanczos[a];[1:v]scale=1280:720:flags=lanczos[b];"
                 "[a][b]hstack=inputs=2[v]")
        subprocess.run([imageio_ffmpeg.get_ffmpeg_exe(),"-v","error","-i",str(a),"-i",str(b),
                       "-filter_complex",filters,"-map","[v]",*encoder(),str(out)],check=True,timeout=450)
        check_movie(out,frames)
        out.replace(results/"day-vs-night.mp4")
    print(results/"day-vs-night.mp4",flush=True)
