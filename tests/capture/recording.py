"""Stress the camera from an engine's real stereo EXR. Does not run a renderer or advance physics."""
from __future__ import annotations

import argparse
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from verify import check,journal,np,OpenEXR,COST_FIELDS


def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("exe",type=Path)
    ap.add_argument("source",type=Path,help="Two-part linear.exr with RGBA HALF and Z FLOAT")
    ap.add_argument("directory",type=Path)
    ap.add_argument("--pairs",type=int,default=48)
    ap.add_argument("--hz",type=int,default=0,help="Zero for unpaced exact mode. Otherwise real-time pacing.")
    ap.add_argument("--rate",type=int,default=0,help="Disk pacing in bytes per second")
    args=ap.parse_args()
    check(1<=args.pairs<=10000 and 0<=args.hz<=480 and args.rate>=0,"invalid recording parameters")
    parts=OpenEXR.File(str(args.source),separate_channels=True).parts
    check([p.header["view"] for p in parts]==["left","right"],"source must be left/right stereo")
    color=np.stack([np.stack([p.channels[c].pixels for c in "RGBA"],axis=2) for p in parts])
    z=np.stack([p.channels["Z"].pixels for p in parts])
    _,height,width,_=color.shape
    check(color.dtype=="float16" and z.dtype=="float32" and z.shape==color.shape[:3],"bad channel format")
    check(np.isfinite(color).all() and np.isfinite(z).all() and np.min(z)>=0,"non-finite source or negative depth")
    print(f"source={args.source} stereo={width}x{height} hz={args.hz} exact={not args.hz} rate={args.rate}")
    args.directory.mkdir(parents=True,exist_ok=True)
    with TemporaryDirectory(dir=args.directory) as tmp:
        raw=Path(tmp)/"source.bin"
        with raw.open("xb") as stream:
            color.tofile(stream)
            z.tofile(stream)
        result=subprocess.run([str(args.exe.resolve()),str(args.directory.resolve()),"--record",str(raw.resolve()),
                               str(width),str(height),str(args.pairs),str(args.hz),str(args.rate)],
                              text=True,capture_output=True)
    print(result.stdout,end="")
    if result.returncode:
        print(result.stderr)
        result.check_returncode()
    stats=dict(item.split("=",1) for item in result.stdout.split())
    take=args.directory/stats["recording"]
    events=journal(take)
    rows=[r for r in events if r["status"]=="written"]
    check(len(rows)==int(stats["written"]),"published frame count")
    check(sum(e.get("count",1) for e in events)==args.pairs,"missing capture entries")
    check(int(stats["dropped"])+len(rows)==args.pairs,"unaccounted capture entries")
    check(args.hz or len(rows)==args.pairs,"exact capture dropped images")
    check(all(r["frame"]==r["index"] and r["version"]==1 and
              abs(r["timing"]["sampleSeconds"]-r["index"]/(args.hz or 24))<1.e-9
              for r in rows),"repeated or skipped camera identity")
    check(sum(r["imageBytes"] for r in rows)==int(stats["image_bytes"]),"reported storage")
    for key in COST_FIELDS:
        if key not in rows[0]: continue
        values=[r[key] for r in rows]
        print(key,dict(zip(("p50","p95","p99","max"),np.percentile(values,[50,95,99,100]).tolist())))
    print("PASS all publication bundles, byte counts, gap accounting and camera identities")


if __name__=="__main__":
    main()
