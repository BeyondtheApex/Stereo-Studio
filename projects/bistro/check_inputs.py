"""Cache, resource shape, timeline and rejection tests for the offline player."""
import hashlib
import json
from pathlib import Path
import sys
import numpy as np
from bake import bake
from run import render
from check_path import distances
from output import decode_normal

def cases(root):
    scene=root/"scene"
    meta=json.loads((scene/"scene.json").read_bytes())
    lighting=json.loads((scene/"lighting.json").read_bytes())
    for item in meta["files"]+lighting["files"]:
        p=scene/(item["name"]+".bin")
        with p.open("rb") as stream:
            if p.stat().st_size!=item["bytes"] or hashlib.sha256(stream.read()).hexdigest()!=item["sha256"]:
                raise ValueError("Stale data file "+p.name)
    v=np.fromfile(scene/"vertices.bin",np.float32).reshape(-1,12)
    np.testing.assert_equal(np.isfinite(v).all(),True)
    t=np.asarray([[[0.,0.,0.],[1.,0.,0.],[0.,1.,0.]],np.zeros((3,3))])
    np.testing.assert_allclose(distances(np.array([.2,.2,2.]),t),[2.,np.sqrt(4.08)])
    np.testing.assert_allclose(distances(np.array([2.,0.,0.]),t),[1.,2.])
    np.testing.assert_allclose(decode_normal(np.array([[.5,.5],[1.,.5],[1.,1.]])),
                               np.array([[0,0,1],[1,0,0],[0,0,-1]]))
    for kw in (dict(width=1279,height=720,fsr=True),dict(width=960,height=0),
               dict(width=960,height=540,name="../other")):
        try:
            bake(root,**kw)
        except ValueError:
            continue
        raise AssertionError(kw)
    # All these inputs must be rejected before a GPU process is launched.
    if (root/"package/fsr.settings.json").exists():
        for kw in (dict(disable=["temporal"]),dict(cut=24),dict(rays=0),
                   dict(capture="-1",warmup=2),dict(capture="0,0"),
                   dict(disable=["fake"]),dict(frames=-1),dict(capture="24"),dict(freeze=.5),dict(camera="route",freeze=1.5)):
            try:
                render(root,"fsr","invalid",**kw)
            except ValueError:
                continue
            raise AssertionError(kw)
    print("Verified cache lengths/digests, finite frames, geometry distances and invalid options")

if __name__=="__main__":
    cases(Path(sys.argv[1]).resolve())
