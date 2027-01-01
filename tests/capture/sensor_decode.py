"""Independent DNG / Exif / EXR and sensor noise tests. No encoder code is imported."""
from __future__ import annotations

from math import exp,sqrt
from pathlib import Path
import subprocess
import sys

from verify import check,validate_take,np,tifffile,OpenEXR,Metrics,compare_takes
from types import SimpleNamespace


def stats(values,mean,variance,label):
    n=values.size
    mu=values.mean()
    var=values.var(ddof=1)
    check(abs(mu-mean)<=7*sqrt(variance/n)+1e-2,f"{label} mean {mu} vs {mean}")
    check(abs(var/variance-1)<.05,f"{label} variance {var} vs {variance}")
    return abs(var/variance-1)


def verify_sensor(take):
    aggregate=Metrics()
    rows=validate_take(take,metrics=aggregate)
    aggregate.report(rows,SimpleNamespace(pairs=None,fps=None,tick_step=None,photon_check=True))
    check([e["status"] for e in rows]==["written"]*11+["invalid"]*3,"wrong sensor audit results")
    reference={"inputSeconds":15.52,"animationSeconds":.125,"simulationSeconds":3.25,
               "physicsTick":9007199254740993,"displaySeconds":16.34,
               "predictedDisplayNs":31760239852968453,"sampleSeconds":3.254}
    for row in rows[:10]:
        check(row["version"]==9007199254740997 and row["timing"]==reference,"clock identities")
    check(rows[10]["timing"]=={"sampleSeconds":3.25},"legacy clock fallback")
    def path(i,name):
        return take/rows[i]["path"]/name
    def codes(i,eye="left"):
        return tifffile.imread(path(i,eye+".dng")).astype(np.float64)

    master=path(0,"linear.exr").read_bytes()
    plane_check=Metrics(path(0,"linear.exr"))
    plane_check.compare(OpenEXR.File(str(path(1,"linear.exr")),separate_channels=True))
    check(plane_check.exact_bytes==512*256*2*8,"source RGBA accounting")
    try:
        plane_check.compare(OpenEXR.File(str(path(5,"linear.exr")),separate_channels=True))
    except ValueError as e:
        check("source bytes" in str(e),"incomplete plane mismatch diagnosis")
    else:
        raise ValueError("source comparator accepted mismatched pixels")
    for i in range(1,5):
        check(path(i,"linear.exr").read_bytes()==master,"sensor changed linear EXR")
    check("sensor" not in rows[0] and rows[1]["sensor"]["iso"]==102400,"metadata path")
    check(rows[9]["sensor"]["iso"]==125 and rows[9]["sensor"]["exposureSeconds"]==1.e-8,"short Exif")
    check(rows[10]["sensor"]["exposureSeconds"]==86400.,"long Exif")
    check(not np.array_equal(codes(0),codes(1)),"matrix has no effect")
    for eye in ["left","right"]:
        check(path(2,eye+".dng").read_bytes()==path(3,eye+".dng").read_bytes(),"repeat not identical")
        check(not np.array_equal(codes(2,eye),codes(4,eye)),"new seed did not change mosaic")

    high=[codes(2),codes(2,"right"),codes(4)]
    errors=[]
    for i,c in enumerate((0,1,1,2)):
        y,x=divmod(i,2)
        m=np.array([[.78,.18,.04],[.07,.81,.08],[.03,.10,.69]])
        light=m[c]@np.array([.125,.375,.25])
        gain=(1.25,.625,1.5)[c]
        expected=256+15872*gain*light
        variance=(15872*gain)**2*light/4096+4.
        groups=[array[y::2,x::2] for array in high]
        for group in groups:
            errors.append(stats(group,expected,variance,"high light"))
        independent=np.corrcoef([g.ravel() for g in groups])
        check(np.max(np.abs(independent-np.eye(3)))<.04,"cross-eye or cross-seed noise correlated")
        check(abs(np.corrcoef(groups[0][:,:-1].ravel(),groups[0][:,1:].ravel())[0,1])<.04,
              "adjacent samples not independent")
    electrons=np.rint((codes(5)-256)/15.5)
    for i,mu in enumerate((2.,3.,1.,2.)): # GBRG
        y,x=divmod(i,2)
        received=electrons[y::2,x::2]
        errors.append(stats(received,mu,mu,"dim light"))
        p0=exp(-mu)
        check(abs(np.mean(received==0)-p0)<7*sqrt(p0*(1-p0)/received.size),"zero electron rate")
    check(np.all(codes(6)==256),"dark level")
    stats(codes(7),256,9+1/12,"read noise")
    check(np.all(codes(8)==8192),"full-well clipping order")
    print(f"PASS flat-field Poisson/read noise, maximum variance error={max(errors):.4%}, "
          "seed replay, eye independence, matrix, Exif, EXR identity and clock precision")


def verify_vulkan_depth(take):
    rows=validate_take(take)
    check([r["status"] for r in rows]==["written","written"]+["invalid"]*7+["written","invalid","invalid","written"],"Vulkan depth audit")
    paths=[take/r["path"]/"linear.exr" for r in rows if r["status"]=="written"]
    check(paths[0].read_bytes()==paths[1].read_bytes(),"worker conversion changed linear EXR bytes")
    near,far=np.float32(.035),np.float32(125)
    raw=(np.arange(2*465*1133)%1024).astype(np.float32).reshape(2,465,1133)/np.float32(1023)
    expected=near*far/(far-raw*(far-near))
    parts=OpenEXR.File(str(paths[1]),separate_channels=True).parts
    for i,part in enumerate(parts):
        np.testing.assert_array_equal(part.channels["Z"].pixels,expected[i])
    layers=OpenEXR.File(str(paths[2]),separate_channels=True).parts
    check(len(layers)==2,"mixed projection layers")
    for part,n,z in zip(layers,[near,np.float32(.5)],[far,np.float32(40)]):
        expected=n*z/(z-np.float32(.5)*(z-n))
        np.testing.assert_array_equal(part.channels["Z"].pixels,np.full((3,7),expected,dtype=np.float32))
    tiny=OpenEXR.File(str(paths[-1]),separate_channels=True).parts[0].channels["Z"].pixels
    expected=np.full((3,7),near*far/(far-np.float32(.5)*(far-near)),dtype=np.float32)
    expected.ravel()[[0,1,2,3,20]]=0
    np.testing.assert_array_equal(tiny,expected)
    check(rows[-1]["invalidDepth"]==3 and rows[-1]["nonFiniteSamples"]==2,"bad normalized depth counters")
    print("PASS deferred depth equals foreground projection, including both scanline tails")


if __name__=="__main__":
    result=subprocess.run(sys.argv[1:],capture_output=True,text=True,timeout=45)
    print(result.stdout,end="")
    if result.returncode:
        print(result.stderr)
        result.check_returncode()
    folder=next(line.split("=",1)[1] for line in result.stdout.splitlines() if line.startswith("sensor=take-"))
    verify_sensor(Path(sys.argv[2])/folder)
    verify_vulkan_depth(Path(sys.argv[2])/next(s.split("=",1)[1] for s in result.stdout.splitlines()
                                             if s.startswith("vkdepth=")))
    burst=Path(sys.argv[2])/next(s.split("=",1)[1] for s in result.stdout.splitlines() if s.startswith("burst="))
    validate_take(burst)
    serial=Path(sys.argv[2])/next(s.split("=",1)[1] for s in result.stdout.splitlines() if s.startswith("serial="))
    compare_takes(burst,serial)
    reused=Path(sys.argv[2])/next(s.split("=",1)[1] for s in result.stdout.splitlines() if s.startswith("reuse="))
    for i,row in enumerate(validate_take(reused)):
        part=OpenEXR.File(str(reused/row["path"]/"linear.exr"),separate_channels=True).parts[0]
        for ch in "RGBA":
            check(np.all(part.channels[ch].pixels.view(np.uint16)==0x3000+i),"reused stale color")
        if (i//2)%2==0:
            check(np.all(part.channels["Z"].pixels==i+1),"reused stale depth")
        else:
            check("Z" not in part.channels,"unexpected recycled Z plane")
