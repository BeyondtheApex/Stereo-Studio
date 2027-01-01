"""Temporal radiance vs independent instantaneous EXRs, including both views."""
import argparse
import csv
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT=Path(__file__).resolve().parents[2]
WORK=Path(os.environ.get('FRAME_WORK',ROOT.parent/'engine-work'))
parser=argparse.ArgumentParser()
parser.add_argument('--studio',type=Path,default=WORK/'build/studio/bin/studio.exe')
parser.add_argument('--python',type=Path,default=Path(sys.executable),help='Python with OpenEXR and numpy')
parser.add_argument('--out',type=Path)
args=parser.parse_args()

def run(*cmd,fail=False):
    r=subprocess.run(cmd,cwd=ROOT,encoding='utf8',errors='replace',capture_output=True,timeout=180)
    text=r.stdout+r.stderr
    assert bool(r.returncode)==fail,text
    return text

def check(out):
    exe=args.studio.resolve()
    def file(name,suffix):return out/(name+suffix)
    def write(key,ir):
        f=file(key,'.ir.json')
        f.write_text(json.dumps(ir),encoding='utf8')
        return f
    def render(ir,tag,start,fps,frames,*extra,exact=True):
        logfile=file(tag,'.csv')
        log=run(exe,'--program',ir,'--headless','--validate','--size','416x240','--depth',
                '--time',str(start),'--fps',str(fps),'--frames',str(frames),'--rate','120',
                '--capture',out/tag,'--metrics',logfile,*(['--exact'] if exact else []),*extra)
        file(tag,'.txt').write_text(log,encoding='utf8')
        assert 'Vulkan errors=0 warnings=0' in log and 'failed=0 invalid=0' in log,log
        folder,=list((out/tag).glob('take-*'))
        photos=[json.loads(line) for line in (folder/'manifest.jsonl').read_text(encoding='utf8').splitlines()]
        with logfile.open() as f:metrics=list(csv.DictReader(f))
        assert all(None not in r and None not in r.values() for r in metrics)
        assert sum(int(r['presented']) for r in metrics)==frames
        for r in metrics:
            parts=[float(r[k]) for k in ('skin_ms','shadow_ms','surface_ms','filter_ms','style_ms','read_ms','display_ms')]
            parts.append(max(0,float(r['exposure_gpu_ms'])))
            assert min(parts)>=0 and abs(sum(parts)-float(r['gpu_ms']))<.0001, r
        assert all(r['status']=='written' for r in photos)
        return folder,photos,metrics
    def compare(take,ref,ulp=1):
        result=json.loads(run(args.python.resolve(),'tests/capture/exposure_check.py','--all','--take',take,
            '--reference-take',ref,'--max-half-ulp',str(ulp)))
        file(take.parent.name,'-comparison.json').write_text(json.dumps(result,indent=2),encoding='utf8')
        assert result['matched']
        print('Reference exposures',result['count'],'pixels outside tolerance',
            sum(e['rgbaOutsideTolerance'] for e in result['exposures']),'depth mismatches',
            sum(e['depthBitMismatches'] for e in result['exposures']),flush=True)
    authored=file('shutter','.ir.json')
    run('node','authoring/build.mjs','tests/authoring/shutter.ts','--out',authored)
    ir=json.loads(authored.read_bytes())
    data=json.loads(authored.read_bytes())
    del data['sequence']['shutter']
    exact=write('instant',data)
    take,photos,m=render(authored,'triangle',3.125,30,7,'--sequence',out/'with')
    assert len(photos)==7 and len(m)==35
    assert sum(int(r['exposure_writes']) for r in m)==7
    assert sum(int(r['exposure_taps']) for r in m)==28
    assert sum(int(r['render_readback_bytes']) for r in m)==7*416*240*2*(8+4+4)
    assert all(int(r['exposure_writes'])==0 or float(r['exposure_gpu_ms'])>=0 for r in m)
    assert all(x['frame']==2+5*i and x['timing']['physicsTick']==375+4*i for i,x in enumerate(photos))
    assert all([t['weight'] for t in x['shutter']['taps']]==[.125,.375,.375,.125] for x in photos)
    assert float(m[0]['time_s'])<3.125 and float(m[-1]['time_s'])>3.325
    ref,_,_=render(exact,'reference',3.1125,240,55,'--photo-hz','240')
    compare(take,ref)
    _,_,_=render(exact,'without-shutter',3.125,30,7,'--sequence',out/'without')
    for png in (out/'with').glob('*.png'):
        assert png.read_bytes()==(out/'without'/png.name).read_bytes(),png
    assert len(list((out/'with').glob('*.png')))==14
    print('Instantaneous display unchanged across hidden samples, readback charged once per exposure.',flush=True)

    # Pictures centered 1/30 s apart overlap in flight and share actual taps.
    # Two close markers finish together on a cut. Exposures on that cut keep
    # only the new camera. The last anchor is the last visible frame.
    s=ir['sequence']
    s.update(shutter=dict(openSeconds=-1/30,closeSeconds=1/30,samples=8,curve=[1,3,2,0,1,2,1,5]))
    path=write('custom',ir)
    custom,rows,metrics=render(path,'custom-overlap',3.125,30,6)
    assert len(rows)==6 and len(metrics)<6*(1+7)
    assert max(int(r['exposure_taps']) for r in metrics)>1
    assert sum(int(r['render_readback_bytes']) for r in metrics)==6*416*240*2*12
    ref,_,_=render(exact,'overlap-ref',3.125-7/240,240,55,'--photo-hz','240')
    compare(custom,ref)
    s['markers']=[{'name':str(i),'at':t,'cut':i==2,'capture':True}
                  for i,t in enumerate([.010,.014,.017,.018])]
    del s['photoHz']
    _,rows,metrics=render(write('cues',ir),'edits',0,90,7)
    assert len(rows)==5
    assert max(int(r['exposure_writes']) for r in metrics)>=2
    for row in rows:
        t=row['timeSeconds']
        taps=row['shutter']['taps']
        assert all((tap['seconds']<.017)==(t<.017) for tap in taps)
        assert abs(sum(tap['weight'] for tap in taps)-1)<1e-9
    assert int(metrics[-1]['presented'])==0
    s['markers']=[]
    for tag,a,b in [('ahead',0,.02),('behind',-.02,0)]:
        s['shutter']=dict(openSeconds=a,closeSeconds=b,curve='box',samples=5)
        _,rows,metrics=render(write(tag,ir),tag,.20,60,5,'--photo-every','2')
        assert len(rows)==3
        assert all(len(row['shutter']['taps'])==5 for row in rows)
        for row in rows:
            assert all(a<tap['seconds']-row['timeSeconds']<b for tap in row['shutter']['taps'])
    _,snaps,single=render(authored,'live',3.125,30,2,exact=False)
    assert len(single)==2 and len(snaps)==2 and all('shutter' not in r for r in snaps)
    print('Overlapping, cut, leading and trailing shutters checked. Realtime mode remained instantaneous.',flush=True)
    for i,change in enumerate([dict(samples=1.5),dict(samples=129),dict(curve=[0]*5),
                               dict(closeSeconds=-1),dict(curve='unknown'),dict(phase=0)]):
        bad=json.loads(json.dumps(ir))
        bad['sequence']['shutter'].update(change)
        invalid=write('invalid'+str(i),bad)
        run('node','authoring/build.mjs','--verify',invalid,fail=True)
        run(exe,'--program',invalid,'--headless','--size','128x80','--frames','1',fail=True)
    print('Both readers rejected six malformed shutter configurations.',flush=True)

if args.out:
    out=args.out.resolve()
    out.mkdir(parents=True,exist_ok=False)
    check(out)
else:
    with tempfile.TemporaryDirectory(prefix='exposure-') as tmp:check(Path(tmp))
