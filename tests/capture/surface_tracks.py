"""Associate independent stereo and temporal surface samples by unique atlas coordinates."""
from __future__ import annotations
from dataclasses import dataclass
import numpy as np
from exposure_check import require
from focus_reel import flat_depth,matrix,rms


@dataclass
class Chart:
    key:np.ndarray
    uv:np.ndarray
    control:np.ndarray
    material:np.ndarray
    pixel:np.ndarray
    world:np.ndarray|None=None


def pack(uv,control,material,pixel,world=None):
    """Keep unique quarter-texel bins only. Duplicate samples are ambiguous."""
    ij=np.floor(uv*4.).astype(np.int64)
    bins=(ij[:,1]<<32)|ij[:,0]
    key,idx,count=np.unique(bins,return_index=True,return_counts=True)
    idx=idx[count==1]
    return Chart(key[count==1],uv[idx],control[idx],material[idx],pixel[idx],
                 world[idx] if world is not None else None)


def positions(view,side,x,y,z):
    """Unproject axial depth from the per-eye perspective matrix in --views."""
    h,w=z.shape
    near,far=float(view["near_m"]),float(view["far_m"])
    ndc=far*(1.-near/z[y,x].astype(np.float64))/(far-near)
    clip=np.stack([(x+.5)*(2./w)-1.,(y+.5)*(2./h)-1.,ndc,np.ones_like(ndc)])
    p=np.linalg.inv(matrix(view,side))@clip
    require(np.all(np.abs(p[3])>1.e-9),"invalid atlas projection")
    return (p[:3]/p[3]).T


def decode(channels,weight,z,control,material,texels=2048,view=None,side=None):
    require(np.array_equal(z.view(np.uint32),channels["Z"].pixels.view(np.uint32)),
            "isolated UV pass changed Z")
    tile,fx,fy=(channels[k].pixels.astype(np.float32) for k in "RGB")
    require(np.all((tile>=0.)&(tile<=64.)),"unexpected atlas ID scale or saturated surface")
    tile*=16.
    valid=(weight>.95)&(tile>=1)&(tile<=1024)&(np.floor(tile)==tile)
    valid&=(fx>=0)&(fx<=1)&(fy>=0)&(fy<=1)
    # Reject silhouettes and invalid neighbours. A resolved MSAA edge may
    # otherwise mix two valid tile IDs into a different, still valid integer.
    interior=valid[1:-1,1:-1]&valid[:-2,1:-1]&valid[2:,1:-1]&valid[1:-1,:-2]&valid[1:-1,2:]
    yy,xx=np.nonzero(interior&flat_depth(z))
    y,x=yy+1,xx+1
    index=tile[y,x]-1.
    uv=np.stack([index%32+fx[y,x],np.floor(index/32)+fy[y,x]],axis=1)*(texels/32.)
    world=positions(view,side,x,y,z) if view is not None else None
    return pack(uv,control[y,x],material[y,x],np.stack([x,y],axis=1),world)


def pair(a,b,threshold=.125,world_limit=None):
    """Conservative nearest matches inside the same bin in source texels."""
    _,i,j=np.intersect1d(a.key,b.key,assume_unique=True,return_indices=True)
    d=a.uv[i]-b.uv[j]
    d2=np.square(d).sum(axis=1)
    ok=d2<=threshold*threshold
    check={}
    if world_limit is not None:
        require(a.world is not None and b.world is not None,"missing geometry for atlas confirmation")
        dist=np.linalg.norm(a.world[i]-b.world[j],axis=1)
        check["unconfirmed"]=int(np.count_nonzero(ok&(dist>world_limit)))
        check["maxCandidateMm"]=float(dist[ok].max(initial=0.)*1000.)
        ok&=dist<=world_limit
        if ok.any():
            check["distanceP95Mm"]=float(np.percentile(dist[ok],95)*1000.)
    i,j=i[ok],j[ok]
    n=len(i)
    if n<32:
        return dict(pairs=n,**check)
    clear=a.control[i]-b.control[j]
    skin=a.material[i]-b.material[j]
    delta=abs(skin-clear)
    index=int(np.argmax(delta))
    previous,current=a.pixel[i[index]],b.pixel[j[index]]
    return dict(pairs=n,clearRms=rms(clear),skinRms=rms(skin),**check,
                deltaP95=float(np.percentile(delta,95)),deltaPeak=float(delta[index]),
                texelP95=float(np.sqrt(np.percentile(d2[ok],95))),
                peakFromX=int(previous[0]),peakFromY=int(previous[1]),
                peakToX=int(current[0]),peakToY=int(current[1]))


def nail_chart(channels,mask,left,z,control,material,view,side):
    """Represent each plate in normalized UVs, leaving repeated charts intact."""
    flag,u,v=(channels[c].pixels for c in "RGB")
    valid=(flag==0)&(mask>.999)&(u>0)&(u<1)&(v>0)&(v<1)
    interior=valid[1:-1,1:-1]&valid[:-2,1:-1]&valid[2:,1:-1]&valid[1:-1,:-2]&valid[1:-1,2:]
    y,x=np.nonzero(interior&flat_depth(z))
    y+=1
    x+=1
    uv=np.stack([u[y,x],v[y,x]],axis=1).astype(np.float32)
    world=positions(view,side,x,y,z)
    return Chart((left[y,x]>.5).astype(int),uv,control[y,x],material[y,x],np.stack([x,y],axis=1),world)


def nail_pairs(a,b,distance,uv_limit=.06):
    """Check repeated coordinates by hand side and mutual geometric proximity.

    Grouping by a shared patch on at least a 12x12 grid limits the search. Different
    fingers can share one such patch. Neither the patch nor side alone proves
    correspondence. Require mutual unique minima of the combined distances.
    """
    resolution=max(12,int(np.sqrt(max(len(a.key),len(b.key))/16.)))
    def key(chart):
        cell=np.clip(np.floor(chart.uv*resolution).astype(int),0,resolution-1)
        return (chart.key*resolution+cell[:,1])*resolution+cell[:,0]
    ak,bk=key(a),key(b)
    order=np.argsort(bk)
    lo=np.searchsorted(bk[order],ak,"left")
    hi=np.searchsorted(bk[order],ak,"right")
    n=hi-lo
    # Pathological constant charts must not produce a quadratic allocation.
    if not n.sum():
        return np.array([],int),np.array([],int)
    require(a.world is not None and b.world is not None,"missing nail geometry")
    require(n.sum()<=1_000_000,"ambiguous plate UVs exceed the candidate budget")
    i=np.repeat(np.arange(len(n)),n)
    start=np.cumsum(n)-n
    j=order[lo[i]+np.arange(n.sum())-start[i]]
    uv2=np.square(a.uv[i]-b.uv[j]).sum(axis=1)/(uv_limit*uv_limit)
    xyz2=np.square(a.world[i]-b.world[j]).sum(axis=1)/(distance*distance)
    valid=(uv2<=1.)&(xyz2<=1.)
    score=(uv2+xyz2)[valid]
    i,j=i[valid],j[valid]
    def winner(indices,total):
        minima=np.full(total,np.inf)
        np.minimum.at(minima,indices,score)
        best=score==minima[indices]
        counts=np.bincount(indices[best],minlength=total)
        return best&(counts[indices]==1)
    unique=winner(i,len(ak))&winner(j,len(bk))
    return i[unique],j[unique]


def nail_pair(a,b,distance):
    i,j=nail_pairs(a,b,distance)
    n=len(i)
    if n<16:
        return dict(pairs=n)
    raw=a.control[i]-b.control[j]
    skin=a.material[i]-b.material[j]
    change=abs(skin-raw)
    maximum=int(np.argmax(change))
    previous,current=a.pixel[i[maximum]],b.pixel[j[maximum]]
    return dict(pairs=n,clearRms=rms(raw),skinRms=rms(skin),
                deltaP95=float(np.percentile(change,95)),deltaPeak=float(change[maximum]),
                normUvP95=float(np.percentile(np.linalg.norm(a.uv[i]-b.uv[j],axis=1),95)),
                distanceP95Mm=float(np.percentile(np.linalg.norm(a.world[i]-b.world[j],axis=1),95)*1000.),
                peakFromX=int(previous[0]),peakFromY=int(previous[1]),
                peakToX=int(current[0]),peakToY=int(current[1]))
