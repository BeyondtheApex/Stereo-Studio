"""Compare full and GPU-only publication with real draws. Needs Pillow from tools/observe."""
import argparse
import csv
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from frame_compare import compare_frames

ROOT=Path(__file__).resolve().parents[2]
WORK=Path(os.environ.get('FRAME_WORK',ROOT.parent/'engine-work'))
sys.path.insert(0,str(ROOT/'tools'))
from bench import check_publication
p=argparse.ArgumentParser()
p.add_argument('--studio',type=Path,default=WORK/'build/studio/bin/studio.exe')
p.add_argument('--out',type=Path)
p.add_argument('--size',default='640x360')
p.add_argument('--frames',type=int,default=121)
args=p.parse_args()

def run(*argv):
    child=subprocess.run(argv,cwd=ROOT,capture_output=True,encoding='utf8',errors='replace',timeout=180)
    output=child.stdout+child.stderr
    assert not child.returncode,output
    return output

def render(root,ir,name,host=False):
    target=root/name
    log=run(args.studio.resolve(),'--headless','--validate','--profile','--fps','30','--rate','120',
        '--frames',str(args.frames),'--size',args.size,'--program',ir,'--sequence',target,
        '--metrics',target.with_suffix('.csv'),*(['--host-state'] if host else []))
    target.with_suffix('.log').write_text(log,encoding='utf8')
    assert 'Vulkan errors=0 warnings=0' in log,log
    assert ('publication=interactive' if host else 'publication=device') in log
    with target.with_suffix('.csv').open() as f:
        rows=list(csv.DictReader(f))
    assert len(rows)==args.frames and len(list(target.glob('*.png')))==2*args.frames
    for i,r in enumerate(rows[1:],1):
        assert int(r['px_tick'])==i*4
        check_publication(i,r,rows[i-1],120)
        submits=int(r['px_sdk_waits'])
        timed=int(r['px_sdk_timed'])
        assert 0<=timed<=submits and submits>0
        assert 0<=float(r['px_sdk_wait_ms'])<1e6
        assert 0<=float(r['px_sdk_gpu_ms'])<1e6
        if not timed:assert float(r['px_sdk_gpu_ms'])==0
        assert int(r['sim_steps'])==int(r['px_solves'])==4
        assert int(r['host_steps'])==(4 if host else 0)
        assert int(r['device_steps'])==(0 if host else 1)
        assert int(r['unpublished_steps'])==(0 if host else 3)
        assert int(r['contacts_sampled'])==int(host) and int(r['valid'])==(1 if host else -1)
        assert int(r['px_host_bytes'])==(704 if host else 0)
        assert int(r['px_path'])==(1 if host else 4)
    return target

def compare(a,b,exact):
    stats=compare_frames(a,b,exact=exact)
    print(a.name,b.name,'changed PNGs',stats['changed'],'channels',stats['channels'],'max value',stats['peak'],
          'worst frame MAE',stats['worstMae'],'mean MAE',stats['meanMae'],flush=True)

def check(root):
    src=root/'cascade.ir.json'
    run('node','authoring/build.mjs','creation/cascade.ts','--out',src)
    mixed=render(root,src,'mixed')
    compare(mixed,render(root,src,'host',True),False)
    compare(mixed,render(root,src,'repeat'),False)
    # Isolate rigid publication without FEM reduction or particle neighbor order.
    ir=json.loads(src.read_bytes())
    for n in ['pad','fluid']:ir['world']['physics'][n]['enabled']=False
    rigid=root/'rigid.ir.json'
    rigid.write_text(json.dumps(ir),encoding='utf8')
    compare(render(root,rigid,'rigid-auto'),render(root,rigid,'rigid-host',True),True)

if args.out:
    args.out.mkdir(parents=True,exist_ok=False)
    check(args.out.resolve())
else:
    with tempfile.TemporaryDirectory(prefix='publication-',dir=WORK) as tmp:
        check(Path(tmp))
