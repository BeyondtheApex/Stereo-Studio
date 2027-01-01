"""Decode layer-major Renderer readbacks without changing linear evidence."""
from pathlib import Path
import json
import numpy as np
from PIL import Image

def byte(a):
    return np.rint(np.clip(a,0,1)*255).astype(np.uint8)

def decode_normal(oct_xy):
    v=oct_xy*2.-1.
    z=1.-np.abs(v).sum(axis=-1,keepdims=True)
    xy=np.where(z>=0,v,(1.-np.abs(v[...,::-1]))*np.where(v>=0,1.,-1.))
    n=np.concatenate((xy,z),axis=-1)
    return n/np.maximum(np.linalg.norm(n,axis=-1,keepdims=True),1.e-8)

def srgb(x):
    x=x.clip(0.,1.)
    return np.where(x<.0031308,12.92*x,1.055*x**(1./2.4)-.055)

def display(rgb,exposure,falloff=True,film=True):
    # Same display transform as Display.slang. The independent Cycles EXR
    # is saved before this transform. Don't fit the exposure to each shot.
    h,w=rgb.shape[:2]
    if falloff:
        u=(np.arange(w,dtype=np.float32)+.5)/w-.5
        v=(np.arange(h,dtype=np.float32)+.5)/h-.5
        rgb=rgb*(1.-.42*(v[:,None]**2+u**2))[...,None]
    into=np.array([[.59719,.35458,.04823],[.076,.90834,.01566],[.0284,.13383,.83777]],np.float32)
    back=np.array([[1.60475,-.53108,-.07367],[-.10208,1.10813,-.00605],[-.00327,-.07276,1.07602]],np.float32)
    x=rgb.clip(0.,65000.)*exposure
    if film:
        y=x@np.array([.2126,.7152,.0722],np.float32)
        x*=1.+1.38/(1.+5.5*y[...,None])
    x=x@into.T
    x=(x*(x+.0245786)-.000090537)/(x*(.983729*x+.432951)+.238081)
    return byte(srgb(x@back.T))

def convert(out:Path,c,i):
    h,w=c['height'],c['width']
    count=len(c["views"])
    stride=24+count*32
    data=np.fromfile(c['parameters'],np.float32,count=stride,offset=4*stride*i)
    near,far=data[4:6]
    info={}
    def save(name,pixels):
        Image.fromarray(np.ascontiguousarray(pixels)).save(out/f"{i}-{name}.png",compress_level=2)
    def floats(path,dtype,shape):
        a=np.fromfile(path,dtype).reshape(shape).astype(np.float32,copy=False)
        if not np.isfinite(a).all():
            raise ValueError(f"Nonfinite pixels in {path}")
        return a
    for src in sorted(out.glob(f"{i}-*.bin")):
        key=src.stem.split("-",1)[1]
        key=key.replace("cacheStats_","extra_").replace("momentStats_","moments_")
        k=key.split("_",1)[0]
        if key=="commands":
            cmds=np.fromfile(src,"<u4").reshape(-1,5)
            stats=dict(instances=int((cmds[:,1]!=0).sum()),
                       submittedTriangles=int((cmds[:,0].astype("uint64")*cmds[:,1]).sum()//3))
            src.with_suffix('.json').write_text(json.dumps(stats))
            info.update(stats)
        elif key in ("base","glass","image","specular","diffuse"):
            scale=1.5 if key=="image" and c["fsr"] else 1
            a=np.fromfile(src,np.uint8).reshape(count,int(h*scale),int(w*scale),4)
            b=np.hstack(a)
            save(key,b[:,:,:3])
            if key=="image":
                if count>1:
                    for eye,img in zip(c["views"],a,strict=True):
                        save("image_"+eye["id"],img[:,:,:3])
                info["rgbMean"]=a[...,:3].mean(axis=(1,2)).tolist()
            if key=="base":
                save("metallic",b[:,:,3])
            if key=="glass":
                save("transmission",b[:,:,3])
                info["interfacePixels"]=(a[:,:,:,3]>0).sum((1,2)).tolist()
        elif key=="normal":
            a=np.hstack(floats(src,"<f2",(count,h,w,4)))
            save("normal",byte(decode_normal(a[...,:2])*.5+.5))
            save("roughness",byte(a[...,2]))
        elif key=="depth":
            z=floats(src,"<f4",(count,h,w))
            d=near*far/(far-z*(far-near))
            info["coverage"]=(z<1).mean((1,2)).tolist()
            info["closestMeters"]=d.min((1,2)).tolist()
            save("depth",byte(1.-np.log1p(np.hstack(d))/np.log1p(far)))
        elif k=="primary":
            # Unique (instance, primitive) pairs in the closest-hit buffer.
            # Distinct from post-frustum triangles and from shaded fragments.
            index=next(j for j,v in enumerate(c["views"]) if key=="primary_"+v["id"])
            a=np.fromfile(src,"<u4").reshape(h,w,2)
            ids,z=a[:,:,0],a[:,:,1].view("<f4")
            if not np.isfinite(z).all():
                raise ValueError("Nonfinite hit depth")
            pixels=ids>0
            keys=np.unique(ids[pixels])-1
            raster=np.fromfile(out/f"{i}-depth.bin","<f4").reshape(count,h,w)[index]
            linear=near*far/(far-raster*(far-near))
            common=pixels&(raster<1.)
            rel=np.abs(linear[common]-z[common])/np.maximum(near,z[common])
            correct=common.copy()
            correct[common]=rel<.002
            correct|=(~pixels)&(raster==1.)
            info[key]=dict(visibleInstances=int(len(np.unique(keys>>18))),visibleTriangles=int(len(keys)),
                           withinPointTwoPercent=float(correct.mean()),relativeErrorP99=float(np.percentile(rel,99)))
            save(key,byte(correct))
        elif k=="extra":
            packed=np.fromfile(src,"<u4").reshape(h,w)
            age=(packed>>24)&7
            hits=(packed>>27)&7
            if age.max()>4 or np.any((age==0)&(hits>0)):
                raise ValueError("Invalid light history age")
            info[key]=dict(maxAge=int(age.max()),hits=int(hits.sum()),fraction=float(np.mean(hits>0)),
                           ageHistogram=np.bincount(age.ravel(),minlength=5).tolist())
            save(key,byte(np.dstack([age/4.,hits/7.,np.zeros_like(age)])))
        elif k=="moments":
            a=floats(src,"<f2",(h,w,2))
            if np.min(a)<0:
                raise ValueError("Negative radiance second moment")
            info[key+"Max"]=a.max((0,1)).tolist()
            save(key,byte(np.dstack((np.sqrt(a)*3,np.zeros((h,w))))))
        elif k=="velocity":
            a=floats(src,"<f2",(h,w,2))
            speed=np.linalg.norm(a,axis=-1)
            info[key+"P99"]=float(np.percentile(speed,99))
            save(key,byte(np.dstack((a/48.+.5,speed/24.))))
        elif k=="reactive":
            a=np.fromfile(src,np.uint8).reshape(h,w)
            info[key+"Mean"]=float(a.mean()/255.)
            save(key,a)
        elif k=="deviceZ":
            z=floats(src,"<f4",(h,w))
            if z.max()>1 or z.min()<0:
                raise ValueError("Invalid device depth")
        elif k in ("hdr","direct","noisy","glossy","spatial","composite"):
            scale=1.5 if k=="hdr" and c["fsr"] else 1
            a=floats(src,"<f2",(int(h*scale),int(w*scale),4))[...,:3]
            info[key+"Range"]=[float(a.min()),float(a.max())]
            save(key,display(a,c['exposure'],False,bool(c['flags']&262144)))
    (out/f"{i}-metrics.json").write_text(json.dumps(info,indent=2)+"\n")
    print(i,info.get('submittedTriangles'),info.get('coverage'),flush=True)
