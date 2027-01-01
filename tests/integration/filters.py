"""Exercise typed HDR filters, independent display/capture paths and physical scratch on Vulkan."""
import argparse
from copy import deepcopy
import csv
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

import numpy as np
import OpenEXR

root=Path(__file__).resolve().parents[2]
work=Path(os.environ.get('FRAME_WORK',root.parent/'engine-work'))
parser=argparse.ArgumentParser()
parser.add_argument('--studio',type=Path,default=work/'build/studio/bin/studio.exe')
parser.add_argument('--out',type=Path)
args=parser.parse_args()
exe=args.studio.resolve()
width,height=375,213

def run(*cmd,fail=False):
    p=subprocess.run(cmd,cwd=root,encoding='utf8',errors='replace',capture_output=True,timeout=150)
    log=p.stdout+p.stderr
    assert bool(p.returncode)==fail,log
    return log

def node(p,name):
    return next(n for n in p['nodes'] if n['id']==name)

def check(folder):
    src=folder/'graph.ir.json'
    run('node','authoring/build.mjs','tests/authoring/filters.ts','--out',src)
    ir=json.loads(src.read_bytes())
    ir['output'].update(preview=False,dng=False)
    bundle=folder/'.studio'/'pipelines'/ir['shading']['module']
    # Follow the production stage table as the pipeline acquires new entries.
    stages=set(json.loads((root/'shaders/entries.json').read_bytes()))
    filters={'filter_'+name for name in ir['shading']['filters']}
    assert len(filters)==6
    entries=json.loads((bundle/'templates.json').read_bytes())['entries']
    assert not list(bundle.glob('*.spv')) and set(entries)==stages|filters
    blobs=bundle/'.studio/renderer'
    assert {p.stem for p in blobs.glob('*.spv')}=={v['module'] for v in entries.values()}
    assert set(ir['shading']) <= {'module', 'params', 'filters', 'version'}
    print('Compiled six filter stages, no source in runtime IR',flush=True)
    def write(p,name):
        path=folder/(name+'.ir.json')
        path.write_text(json.dumps(p),encoding='utf8')
        return path
    def render(p,name,*extra,photos=True):
        file=write(p,name) if isinstance(p,dict) else p
        take=folder/(name+'-take')
        flags=['--depth','--capture',take,'--exact','--photo-hz','90'] if photos else []
        metrics=folder/(name+'.csv')
        text=run(exe,'--headless','--validate','--size',f'{width}x{height}','--samples','4',
                 '--frames','5','--time','1.25','--fps','30','--program',file,'--metrics',metrics,
                 '--sequence',folder/name,*flags,*extra)
        (folder/(name+'.txt')).write_text(text,encoding='utf8')
        assert 'Vulkan errors=0 warnings=0' in text,text
        frames=sorted((folder/name).glob('*.png'))
        with metrics.open() as f:rows=list(csv.DictReader(f))
        assert len(frames)==10 and sum(int(r['presented']) for r in rows)==5
        for r in rows:
            values=[float(r[k]) for k in ('skin_ms','shadow_ms','surface_ms','filter_ms','style_ms','read_ms','display_ms')]
            values.append(max(0,float(r['exposure_gpu_ms'])))
            assert min(values)>=0 and abs(sum(values)-float(r['gpu_ms']))<.0001,r
            if r['filter_draws']=='0':assert float(r['filter_ms'])==0
        files=[]
        if photos:
            only,=list(take.glob('take-*'))
            records=[json.loads(s) for s in (only/'manifest.jsonl').read_text(encoding='utf8').splitlines()]
            assert len(records)==13 and all(r['status']=='written' and not r.get('nonFiniteSamples') for r in records)
            files=[only/x['path']/'linear.exr' for x in records]
        return text,[f.read_bytes() for f in frames],files,rows

    saved=folder/'保存'/'portable.ir.json'
    log,frames,clean,rows=render(ir,'display','--save-program',saved,'--workers','0')
    assert 'filters=5 kernels=4 scratch_images=4' in log and 'display_slot=4 capture_slot=0' in log
    sizes={k:int(v) for k,v in re.findall(r'(\w+_bytes)=(\d+)',log)}
    assert sizes['unshared_bytes']-sizes['scratch_bytes']==((width+1)//2)*((height+1)//2)*4
    assert len(rows)==13 and all(int(r['filter_draws'])==int(r['presented'])*5 for r in rows)
    _,reloaded,_,_=render(saved,'reloaded','--parallel-frame',photos=False)
    assert reloaded==frames
    print('Three masks use two targets. Display-only work skipped on all eight hidden samples.',flush=True)
    base=deepcopy(ir)
    base['nodes']=[n for n in base['nodes'] if n['op']!='filter']
    node(base,'grade')['inputs']=['surface']
    _,plain,ref,rows=render(base,'base')
    assert all(a!=b for a,b in zip(plain,frames)) and all(r['filter_draws']=='0' for r in rows)
    direct=deepcopy(ir)
    node(direct,'grade')['inputs']=['surface']
    node(direct,'photo')['inputs']=['mix']
    direct['nodes'].reverse()
    _,same,_,rows=render(direct,'capture-only',photos=False)
    assert same==plain and all(r['filter_draws']=='0' for r in rows)
    _,same,tinted,rows=render(direct,'routed')
    assert same==plain and all(r['filter_draws']=='5' for r in rows)
    for raw,other,adjusted in zip(clean,ref,tinted):
        a,b,c=[OpenEXR.File(str(f),separate_channels=True) for f in (raw,other,adjusted)]
        assert len(a.parts)==len(b.parts)==len(c.parts)==2
        for x,y,z in zip(a.parts,b.parts,c.parts):
            for key in 'RGBAZ':np.testing.assert_array_equal(x.channels[key].pixels,y.channels[key].pixels)
            np.testing.assert_array_equal(x.channels['Z'].pixels,z.channels['Z'].pixels)
            assert np.mean(np.abs(x.channels['R'].pixels.astype(float)-z.channels['R'].pixels))>.005
    print('Opposite routes preserve all 26 raw RGB+Z views and all ten display images, including reversed IR.',flush=True)

    field=deepcopy(ir)
    field['nodes']+= [
        dict(op='filter',kernel='eyeField',id='small',inputs=['surface']),
        dict(op='filter',kernel='unpack',id='resolve',inputs=['small'])]
    node(field,'photo')['inputs']=['resolve']
    field['sequence']=dict(version=1,shutter=dict(openSeconds=-1/180,closeSeconds=1/180,samples=3,curve='box'))
    _,same,eyes,rows=render(field,'quarter')
    assert same==frames and max(int(r['filter_draws']) for r in rows)==7
    assert min(int(r['filter_draws']) for r in rows)==2
    for f in eyes:
        for i,part in enumerate(OpenEXR.File(str(f),separate_channels=True).parts):
            for k,v in zip('RGB',(.125+.5*i,((width+3)//4)/1024,((height+3)//4)/1024)):
                np.testing.assert_array_equal(part.channels[k].pixels,np.float16(v))
    print('Independent eye identity and ceil-divided quarter extents survived 4x MSAA and exact shutters.',flush=True)

    def reject(p,tag):
        file=write(p,'bad-'+tag)
        run('node','authoring/build.mjs','--verify',file,fail=True)
        run(exe,'--program',file,'--headless','--frames','1','--size','128x96',fail=True)
    for tag,name,change in [
        ('cycle','a',dict(inputs=['mix'])),('arity','mix',dict(inputs=['surface','c'])),
        ('order','tinted',dict(inputs=['c','surface'])),('color','photo',dict(inputs=['b'])),
        ('unknown','b',dict(kernel='absent')),('orphan','grade',dict(inputs=['surface'])),
        ('unsafe','mix',dict(kernel='../join')),('self','c',dict(inputs=['c']))]:
        bad=deepcopy(ir);node(bad,name).update(**change);reject(bad,tag)
    for d in (0,2,3):
        bad=deepcopy(ir);bad['shading']['filters']['join']['divisor']=d;reject(bad,'size'+str(d))
    bad=deepcopy(ir)
    bad['shading']['filters']['BLUR']=dict(bad['shading']['filters']['blur'],name='BLUR')
    reject(bad,'case')
    bad=deepcopy(ir);bad['shading']['filters']['select']['divisor']=4
    assert 'signatures mismatch' in run(exe,'--program',write(bad,'mismatch'),'--headless','--frames','1',fail=True)
    binary=blobs/(entries['filter_blur']['module']+'.spv')
    data=bytearray(binary.read_bytes());data[-1]^=1;binary.write_bytes(data)
    assert 'Damaged shader module filter_blur' in run(exe,'--program',src,'--headless','--frames','1',fail=True)
    run('node','authoring/build.mjs','tests/authoring/filters.ts','--out',src)
    assert binary.read_bytes()!=data
    print('Both graph readers rejected twelve malformed cases. Signature drift and corrupt stage rejected.',flush=True)

if args.out:
    out=args.out.resolve()
    out.mkdir(parents=True,exist_ok=False)
    check(out)
else:
    with tempfile.TemporaryDirectory(prefix='stereo-filters-',dir=work) as tmp:check(Path(tmp))
