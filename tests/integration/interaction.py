"""Replay both authored hands and optionally a hardware or mock OpenXR capture."""
from pathlib import Path
import json, argparse, csv, subprocess, tempfile, os

ROOT=Path(__file__).resolve().parents[2]
WORK=Path(os.environ.get("FRAME_WORK",ROOT.parent/'engine-work'))
p=argparse.ArgumentParser()
p.add_argument('--studio',type=Path,default=WORK/'build/studio/bin/studio.exe')
p.add_argument('--out',type=Path)
p.add_argument('--xr-input',type=Path)
p.add_argument('--xr-events',type=Path)
args=p.parse_args()
if bool(args.xr_input)!=bool(args.xr_events):p.error('XR input and event trace go together')

def run(*cmd,reject=None):
    r=subprocess.run(cmd,cwd=ROOT,encoding='utf8',errors='replace',capture_output=True,timeout=120)
    log=r.stdout+r.stderr
    if reject:
        assert r.returncode!=0 and reject in log,log
    else:
        assert r.returncode==0,log
    return log

def read(file):
    return [json.loads(line) for line in file.read_text(encoding='utf8').splitlines()]

def check(root):
    def file(name,ext):return root/(name+ext)
    def author(source,name,trace=None,**options):
        ir=file(name,'.ir.json')
        run('node','authoring/build.mjs',source,'--out',ir,*(['--asset','hands='+str(trace)] if trace else []),**options)
        return ir
    def draw(name,ir,frames=148,fps=30):
        log=run(args.studio.resolve(),'--headless','--validate','--program',ir,'--size','512x288','--fps',str(fps),
            '--frames',str(frames),'--rate','120','--sequence',root/name,'--probes',file(name,'-pose.csv'),
            '--metrics',file(name,'.csv'),'--events',file(name,'-events.jsonl'),'--input-log',file(name,'.jsonl'))
        assert 'Vulkan errors=0 warnings=0' in log,log
        assert len(list((root/name).glob('*.png')))==2*frames
        return read(file(name,'-events.jsonl'))
    source=author('creation/answer.ts','gesture')
    a=draw('gesture',source)
    trace=file('gesture','.jsonl')
    replay='creation/recorded-answer.ts'
    b=draw('playback',author(replay,'playback',trace))
    for image in (root/'gesture').glob('*.png'):
        assert image.read_bytes()==(root/'playback'/image.name).read_bytes(),image
    assert file('gesture','-pose.csv').read_bytes()==file('playback','-pose.csv').read_bytes()
    assert [e for e in a if e['type']=='marker']==[e for e in b if e['type']=='marker']
    assert {e['hand'] for e in b if e['type']=='ownership' and e['owner']=='replay'}=={'left','right'}
    print('148 stereo frames and body probes identical, marker ticks and both hands preserved.',flush=True)
    lines=read(trace)
    def variant(data,tag):
        t=file(tag,'.jsonl')
        t.write_text(''.join(json.dumps(x)+'\n' for x in data),encoding='utf8')
        return t
    author(replay,'bad',variant([lines[2],lines[0]],'bad'),reject='Nonmonotonic')
    author(replay,'epoch',variant([{**lines[1],"epoch":2}],'epoch'),reject='Missing input epoch')
    # Idle and explicitly unavailable controls must replace any old take.
    idle=lines[:2]
    idle[1]['right']['owner']='unavailable'
    program=json.loads(author(replay,'idle',variant(idle,'idle')).read_bytes())
    assert not program['sequence'].get('replay') and program['sequence']['ownership'][-1]['owner']=='unavailable'
    print('Rejected out-of-order and missing epochs. Idle input cleared the previous take.')
    if args.xr_input:
        capture=read(args.xr_input)
        ticks=[r for r in capture if r['kind']=='fixed_input']
        assert ticks and all(v['tick']==j for j,v in enumerate(ticks,1))
        ir=author('tests/xr/controller-replay.ts','control',args.xr_input.resolve())
        events=draw('control',ir,len(ticks)+1,120)
        def interaction(data):
            return [(e['tick'],e['type'],e['value'],e.get('cancelled',False)) for e in data if e['type'] in {'grab','release'}]
        expected=interaction(read(args.xr_events))
        assert expected and interaction(events)==expected,(expected,interaction(events))
        print('Fixed physics replay matched',len(expected),'grabs and releases over',len(ticks),'steps.')

if args.out:
    args.out.mkdir(exist_ok=False,parents=True)
    check(args.out.resolve())
else:
    with tempfile.TemporaryDirectory(prefix='interaction-',dir=WORK) as tmp:
        check(Path(tmp))
