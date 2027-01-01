"""Render the daylight volumes once with the same RayQuery geometry as the game."""
import hashlib
import json
from pathlib import Path
import sys

import numpy as np

from bake import bake,digest
from run import render

def bake_field(root):
    scene=root/"scene"
    meta=json.loads((scene/"scene.json").read_bytes())
    bake(root,1280,720,False,False,name="field",entry="field")
    out=render(root,"field","field",frames=1,first=True,validate=True,steps=True)
    run=json.loads((out/"run.json").read_bytes())
    if run["errors"] or run["warnings"] or run["gpu"]["hierarchyReads"]!=1:
        raise ValueError("Invalid probe bake")
    raw=(out/"0-field.bin").read_bytes()
    cells=np.frombuffer(raw,"<f2").reshape(meta["stats"]["probes"],6,4)
    if not np.isfinite(cells).all() or cells.min()<0 or cells[:,:,3].max()>1 or cells[:,:,:3].max()<=0:
        raise ValueError("Bad probe radiance")
    light=json.loads((scene/"lighting.json").read_bytes())
    params=np.fromfile(out/"parameters.bin",np.float32)
    np.testing.assert_allclose(params[16:20],light["sun"],rtol=1e-6)
    for t in light["files"]:
        if digest(scene/(t["name"]+".bin"))!=t["sha256"]:
            raise ValueError("Stale IBL file "+t["name"])
    (scene/"field.bin").write_bytes(raw)
    meta["files"]=[x for x in meta["files"] if x["name"]!="field"]
    meta["files"].append(dict(name="field",bytes=len(raw),sha256=hashlib.sha256(raw).hexdigest()))
    (scene/"scene.json").write_text(json.dumps(meta,separators=(",",":"))+"\n",encoding="utf8")
    print("Daylight field",cells.shape,len(raw),"bytes",np.percentile(cells[:,:,:3],[5,50,95,100]))

if __name__=="__main__":
    bake_field(Path(sys.argv[1]).resolve())
