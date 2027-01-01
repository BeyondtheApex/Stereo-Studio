"""Check the production Slang sphere occlusion via multiview FP16 linear captures."""
from pathlib import Path
import argparse
import json
import os
import subprocess
import tempfile

import OpenEXR
import numpy as np

ROOT=Path(__file__).resolve().parents[2]
WORK=Path(os.environ.get('FRAME_WORK',ROOT.parent/'engine-work'))

def projected(width,height):
    # Integrate the spherical cap clipped by a cosine hemisphere. The
    # smaller segment uses the tilted-patch integral with positive atan2
    # arguments, avoiding inverses at the tangent and polar endpoints.
    c=np.linspace(-1.,1.,width)[None,:]
    q=np.linspace(0.,1.,height)[:,None]
    s=np.sqrt(1-q*q)
    u=np.minimum(1.,np.abs(c)/np.maximum(s,1e-30))
    v=np.sqrt(1-u*u)
    segment=(np.arctan2(s*v,q)-s*q*v-s**3*u*np.arctan2(v,q*u))/np.pi
    return np.maximum(0,c)*s*s+segment

def check(folder,player):
    width,height=1025,513
    def run(*args):
        proc=subprocess.run(args,cwd=ROOT,capture_output=True,encoding='utf8',errors='replace',timeout=120)
        log=proc.stdout+proc.stderr
        assert proc.returncode==0,log
        return log
    ir=folder/'horizon.ir.json'
    run('node','authoring/build.mjs','tests/authoring/horizon.ts','--out',ir)
    scene=json.loads(ir.read_bytes())
    scene['output'].update(preview=False,dng=False)
    ir.write_text(json.dumps(scene),encoding='utf8')
    take=folder/'photos'
    log=run(player,'--headless','--validate','--program',ir,'--frames','1','--size',f'{width}x{height}',
            '--exact','--capture',take,'--photo-hz','30','--fps','30')
    (folder/'render.txt').write_text(log,encoding='utf8')
    assert 'Vulkan errors=0 warnings=0' in log,log
    path,=take.glob('take-*/**/linear.exr')
    frame=OpenEXR.File(str(path),separate_channels=True)
    assert len(frame.parts)==2
    expected=projected(width,height)
    previous=None
    for eye,part in enumerate(frame.parts):
        a,b,none=[part.channels[k].pixels.astype(np.float64) for k in 'RGB']
        assert np.all(none==0) and a.min()>=0 and a.max()<=1
        assert np.all(a[-1]==0) and np.all(a[:,0]==0)
        assert np.allclose(a[0],np.linspace(0,1,width),atol=.0005)
        assert np.allclose(a,b[:,::-1],atol=.0005)
        err=np.abs(a-expected)
        print('Eye',eye,'Samples',err.size,'max',err.max(),'mean',err.mean(),'p99',np.quantile(err,.99))
        assert err.max()<.0016 and err.mean()<.00045
        assert np.diff(a,axis=1).min()>=-.0005 and np.diff(a,axis=0).max()<=.0005
        if previous is not None:np.testing.assert_allclose(a,previous,atol=.0005)
        previous=a

if __name__=='__main__':
    cli=argparse.ArgumentParser()
    cli.add_argument('--out',type=Path)
    cli.add_argument('--studio',type=Path,default=WORK/'build/studio/bin/studio.exe')
    args=cli.parse_args()
    if args.out:
        args.out.mkdir(parents=True,exist_ok=False)
        check(args.out.resolve(),args.studio.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='horizon-') as folder:check(Path(folder),args.studio.resolve())
