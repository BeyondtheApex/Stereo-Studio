"""Pack linked Blender maps to the native renderer's BC7 DDS mip chains."""
from concurrent.futures import ProcessPoolExecutor
import hashlib
import io
import json
import math
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def setup(folder, source):
    global np, Image, codec, ffmpeg
    sys.path[:0] = [str(Path(folder)/"py"),str(Path(source)/"py")]
    import numpy as np
    from PIL import Image
    import ispc_texcomp as codec
    import imageio_ffmpeg
    ffmpeg = imageio_ffmpeg.get_ffmpeg_exe()


def encode(path, image, srgb, alpha):
    w, h = image.size
    header = bytearray(148)
    mips = int(math.log2(max(w,h)))+1
    struct.pack_into("<4s7I",header,0,b"DDS ",124,0xA1007,h,w,((w+3)//4)*((h+3)//4)*16,0,mips)
    struct.pack_into("<II4s",header,76,32,4,b"DX10")
    struct.pack_into("<I",header,108,0x401008)
    struct.pack_into("<5I",header,128,99 if srgb else 98,3,0,1,0)
    profile = codec.BC7EncSettings.from_profile("alpha_fast" if alpha else "veryfast")
    payload = bytearray()
    for level in range(mips):
        width, height = max(1,w>>level),max(1,h>>level)
        if level:
            image = image.resize((width,height),Image.Resampling.BOX)
        pixels = np.asarray(image)
        if width%4 or height%4:
            pixels = np.pad(pixels,((0,-height%4),(0,-width%4),(0,0)),mode="edge")
        src = codec.RGBASurface(pixels.tobytes(),pixels.shape[1],pixels.shape[0])
        data = codec.compress_blocks_bc7(src,profile)
        if len(data)!=((width+3)//4)*((height+3)//4)*16:
            raise ValueError(f"BC7 payload length mismatch for {path} mip {level}")
        payload.extend(data)
    with tempfile.NamedTemporaryFile(dir=path.parent,delete=False) as out:
        out.write(header)
        out.write(payload)
    Path(out.name).replace(path)
    return dict(uri=path.name,width=w,height=h,mips=mips,bytes=len(payload),
                format="bc7-srgb" if srgb else "bc7-unorm")


def clamp_size(im, limit):
    if max(im.size)>limit:
        ratio = limit/max(im.size)
        return im.resize(tuple(max(1,round(v*ratio)) for v in im.size),Image.Resampling.LANCZOS)
    return im


def read(path):
    with Image.open(path) as im:
        return im.convert("RGBA")


def pack_job(job):
    directory, output, limit, key, spec = job
    purpose, filename, param = spec
    path = output/(key+".dds")
    info = output/(key+".json")
    if info.is_file() and path.is_file():
        desc = json.loads(info.read_bytes())
        if desc["bytes"]+148==path.stat().st_size:
            return desc
    src = directory/filename
    srgb = purpose in ("base","screen","emission")
    alpha = False
    extra = {}
    if purpose=="screen":
        # Decode a single existing billboard frame. Never process an audio stream.
        data = subprocess.check_output([ffmpeg,"-v","error","-i",str(src),"-an","-vf",
            f"select=eq(n\\,{param})","-frames:v","1","-f","image2pipe","-vcodec","png","pipe:1"])
        if not data:
            raise ValueError(f"Video {src.name} has no frame {param}")
        im = Image.open(io.BytesIO(data)).convert("RGBA")
    else:
        im = read(src)
    if purpose=="base":
        h = np.array(im.getchannel("A").histogram(),np.float64)
        h /= h.sum()
        alpha = h[:250].sum()>.00001
        extra["coverage"] = [float(h[:5].sum()),float(h[16:240].sum()),float(h[250:].sum()),
                             float(h@np.arange(256)/255)]
        if not alpha:
            im.putalpha(255)
    elif purpose=="normal":
        # The Blender group uses the alpha and green channels as tangent XY.
        # Filter these signed channels before reconstructing the positive Z.
        x = clamp_size(im.getchannel("A"),limit)
        y = clamp_size(im.getchannel("G"),limit)
        tx,ty = (np.asarray(c,dtype=np.float32)*(2/255)-1 for c in (x,y))
        z = np.sqrt(np.maximum(0,1-tx*tx-ty*ty))
        im = Image.merge("RGBA",(x,y,Image.fromarray((z*127.5+128).clip(0,255).astype("u1")),
                                  Image.new("L",x.size,255)))
    elif purpose=="roughMetal":
        r,g,_,_ = im.split()
        im = Image.merge("RGBA",(Image.new("L",im.size,255),g,r,Image.new("L",im.size,255)))
    elif purpose=="emission":
        mask = im.getchannel("B")
        if mask.getextrema()[1] < 4:
            return None
        mask = clamp_size(mask,limit)
        color = read(directory/param).convert("RGB").resize(mask.size, Image.Resampling.BILINEAR)
        rgb = np.asarray(color,dtype=np.float32)/255
        linear = np.where(rgb<=.04045,rgb/12.92,((rgb+.055)/1.055)**2.4)
        energy = linear*(np.asarray(mask,dtype=np.float32)/255)[:,:,None]
        extra["radiance"] = energy.mean((0,1),dtype=np.float64).tolist()
        rgb = np.where(energy<=.0031308,energy*12.92,1.055*energy**(1/2.4)-.055)
        im = Image.fromarray((rgb*255+.5).clip(0,255).astype("u1")).convert("RGBA")
    elif purpose=="directNormal":
        im.putalpha(255)
    result = encode(path,clamp_size(im,limit),srgb,alpha)
    result.update(extra)
    info.write_text(json.dumps(result),encoding="utf-8")
    return result


def convert(root, directory, source, limit=2048, workers=6):
    raw = root/"raw/scene"
    geometry = json.loads((raw/"geometry.json").read_bytes())
    output = root/"maps"
    output.mkdir(exist_ok=True)
    jobs = {}
    sources = {}
    def register(kind,file,arg=None):
        if not file:
            return None
        cap = limit if kind in ("base","screen") else min(1024,limit)
        spec = (kind,file,arg)
        dependencies = [file] + ([arg] if kind=="emission" else [])
        for dep in dependencies:
            if dep not in sources:
                sources[dep] = hashlib.sha256((directory/dep).read_bytes()).hexdigest()
        revision = ("bc7-v1",cap,spec,[sources[d] for d in dependencies])
        key = hashlib.sha256(json.dumps(revision).encode()).hexdigest()[:24]
        jobs[key] = (directory,output,cap,key,spec)
        return key
    for m in geometry["materials"]:
        base = m.get("base")
        if m["kind"]=="movie":
            m["colorMap"] = m["emitMap"] = register("screen",base,m["frame"])
        else:
            m["colorMap"] = register("base",base)
            if m.get("mask"):
                m["mrMap"] = register("roughMetal",m["mask"])
                m["emitMap"] = register("emission",m["mask"],base)
            if m.get("normal") and m.get("strength"):
                if m["kind"]=="principled":
                    m["normalMap"] = register("directNormal",m["normal"])
                elif m.get("normalAlpha"):
                    m["normalMap"] = register("normal",m["normal"])
    print("Packing",len(jobs),"unique texture requests using",workers,"workers",flush=True)
    maps = []
    ids = {}
    with ProcessPoolExecutor(workers,initializer=setup,initargs=(root,source)) as pool:
        for i,(k,desc) in enumerate(zip(jobs,pool.map(pack_job,jobs.values()))):
            if desc is not None:
                ids[k]=len(maps)
                maps.append(desc)
            if (i+1)%100==0:
                print(i+1,"/",len(jobs),"texture requests",flush=True)
    for m in geometry["materials"]:
        for key in ("colorMap","mrMap","normalMap","emitMap"):
            m[key]=ids.get(m.get(key),-1)
    geometry["textures"]=maps
    (raw/"packed.json").write_text(json.dumps(geometry,ensure_ascii=False),encoding="utf-8")
    print("Packed",len(maps),"maps",round(sum(t["bytes"] for t in maps)/2**20,1),"MiB",flush=True)


if __name__=="__main__":
    convert(Path(sys.argv[1]),Path(sys.argv[2]),Path(sys.argv[3]),int(sys.argv[4]),int(sys.argv[5]))
