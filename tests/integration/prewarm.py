"""Cold and prepared slots must produce identical visible and photographic samples."""
import argparse
import csv
from hashlib import sha256
import json
import os
from pathlib import Path
import subprocess
import tempfile

root=Path(__file__).resolve().parents[2]
work=Path(os.environ.get('FRAME_WORK',root.parent/'engine-work'))
parser=argparse.ArgumentParser()
parser.add_argument('--studio',type=Path,default=work/'build/studio/bin/studio.exe')
parser.add_argument('--out',type=Path)
args=parser.parse_args()

def run(*cmd):
    p=subprocess.run(cmd,cwd=root,encoding='utf8',errors='replace',capture_output=True,timeout=170)
    assert not p.returncode,p.stdout+p.stderr
    return p.stdout+p.stderr

def take(folder,ir,origin,warm):
    folder.mkdir()
    metrics=folder/'timing.csv'
    flags=['--prewarm-frames'] if warm else []
    log=run(args.studio.resolve(),'--headless','--validate','--size','384x216','--frames','8',
        '--program',ir,'--time',str(origin),'--fps','30','--prewarm','--sequence',folder/'frames',
        '--metrics',metrics,'--capture',folder/'still','--photo-hz','12','--depth','--exact',
        '--events',folder/'events.jsonl','--actors',folder/'actors.csv','--input-log',folder/'input.jsonl',*flags)
    (folder/'log.txt').write_text(log,encoding='utf8')
    assert 'Vulkan errors=0 warnings=0' in log and ('warmup_render_slots=3 ' in log)==warm,log
    assert len(list((folder/'frames').glob('*.png')))==16
    take,=(folder/'still').glob('take-*')
    manifest=take/'manifest.jsonl'
    records=[json.loads(l) for l in manifest.read_text(encoding='utf8').splitlines()]
    assert len(records)>=3 and all(r['status']=='written' for r in records)
    with metrics.open() as f:rows=list(csv.DictReader(f))
    assert sum(int(r['presented']) for r in rows)==8
    assert all(int(r['frame'])==i and float(r['time_s'])>=0 for i,r in enumerate(rows))
    keys=('frame','time_s','tick','version','animation_s','presentation','presented','owner','left_owner',
          'photo','sim_steps','render_upload_bytes','render_readback_bytes','filter_draws','draws')
    stats=[tuple(r[k] for k in keys) for r in rows]
    files={p.relative_to(folder).as_posix():sha256(p.read_bytes()).hexdigest()
           for p in [*sorted((folder/'frames').glob('*.png')),folder/'actors.csv',folder/'events.jsonl',folder/'input.jsonl']}
    for file in take.rglob('*'):
        if not file.is_file():continue
        data=file.read_bytes()
        if file.suffix in ('.json','.jsonl'):
            # Actual disk timing varies across runs. Preserve every field
            # describing camera state, simulations, order and artifact identity.
            items=[json.loads(line) for line in data.splitlines()] if file.suffix=='.jsonl' else [json.loads(data)]
            for row in items:
                for key in ('admissionMs','copyMs','queueMs','writeMs','latencyMs'):
                    if key in row:assert row.pop(key)>=0
            data=json.dumps(items,sort_keys=True).encode('utf8')
        files['exposure/'+file.relative_to(take).as_posix()]=sha256(data).hexdigest()
    return stats,files

def check(out):
    for name,origin in [('soft-light',0),('meeting',3.08),('light-trace',1.48)]:
        ir=out/(name+'.ir.json')
        run('node','authoring/build.mjs','creation/'+name+'.ts','--out',ir)
        cold,base=take(out/(name+'-cold'),ir,origin,False)
        hot,actual=take(out/(name+'-prepared'),ir,origin,True)
        assert cold==hot,name
        assert actual==base,[k for k in set(actual)|set(base) if actual.get(k)!=base.get(k)]
        print(name,len(hot),'samples',len(actual),'files match excluding measured I/O timings',flush=True)

if args.out:
    d=args.out.resolve()
    d.mkdir(exist_ok=False,parents=True)
    check(d)
else:
    with tempfile.TemporaryDirectory(prefix='prewarm-',dir=work) as d:check(Path(d))
