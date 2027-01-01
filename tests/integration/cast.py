"""Load, schedule and render a reusable rig and two different interacting actors."""
import csv
import json
import math
import os
import argparse
import subprocess
import tempfile
from pathlib import Path

ROOT=Path(__file__).resolve().parents[2]
WORK=Path(os.environ.get('FRAME_WORK',ROOT.parent/'engine-work'))
parser=argparse.ArgumentParser()
parser.add_argument('--studio',type=Path,default=WORK/'build/studio/bin/studio.exe')
parser.add_argument('--out',type=Path)
args=parser.parse_args()

def run(*cmd,reject=''):
    r=subprocess.run(cmd,cwd=ROOT,encoding='utf8',errors='replace',capture_output=True,timeout=120)
    text=r.stdout+r.stderr
    if reject:
        assert r.returncode and reject in text,(reject,text)
    else:
        assert not r.returncode,text
    return text

def values(row,field):
    return [float(row[field+'_'+i]) for i in 'xyz']

def gaze(row):
    g=values(row,'gaze')
    delta=[p-q for p,q in zip(values(row,'target'),values(row,'eyes'))]
    length=math.hypot(*delta)*math.hypot(*g)
    return math.degrees(math.acos(min(1,max(-1,sum(a*b for a,b in zip(g,delta))/length))))

def check(out):
    def file(name,suffix):return out/(name+suffix)
    def author(src,name):
        p=file(name,'.ir.json')
        run('node','authoring/build.mjs',src,'--out',p)
        return p
    def render(ir,name,n,*extra,fps=30):
        log=run(args.studio.resolve(),'--headless','--validate','--program',ir,'--frames',str(n),
            '--actors',file(name,'-actors.csv'),'--metrics',file(name,'.csv'),
            '--sequence',out/name,'--fps',str(fps),'--size','512x288',*extra)
        file(name,'.log').write_text(log,encoding='utf8')
        assert 'Vulkan errors=0 warnings=0' in log,log
        assert len(list((out/name).glob('*.png')))==2*n
        with file(name,'-actors.csv').open() as f:rows=list(csv.DictReader(f))
        return log,rows
    def parity(ir,name,n,actors,meshes):
        log,rows=render(ir,name,n,'--workers','4','--parallel-frame')
        assert len(rows)==actors*n and f'actors={actors} meshes={meshes} ' in log
        _,base=render(ir,name+'-serial',n,'--workers','0')
        assert rows==base
        for p in (out/name).glob('*.png'):
            assert p.read_bytes()==(out/(name+'-serial')/p.name).read_bytes(),p.name
        assert (out/name/'f000000.png').read_bytes()!=(out/name/'f000000-right.png').read_bytes()
        print(name,'poses and',2*n,'eye images matched across worker counts')
        return rows
    trio=author('tests/authoring/trio.ts','trio')
    rows=parity(trio,'three',91,3,1)
    for i in range(91):
        lead,east,west=rows[3*i:3*i+3]
        assert [r['name'] for r in [lead,east,west]]==['$lead','east','west']
        assert float(lead['left_sleeve'])==0 and float(lead['left_palm_y'])<1
        t=i/30
        assert abs(float(east['local_s'])-(t if t<1 else 1 if t<=2 else t-1))<1e-6
        assert abs(float(west['local_s'])-abs(2-t))<1e-6
        if 30<=i<=60:assert float(east['left_sleeve'])>.9 and float(east['left_palm_y'])>1.6
        if i==60:assert float(west['left_palm_y'])<1
        if i==90:assert float(west['left_palm_y'])>1.6 and float(east['left_palm_y'])<1
    pair=author('creation/meeting.ts','pair')
    rows=parity(pair,'meeting',267,2,2)
    # The partial pole blend used to jump across the antipodal branch at
    # entry and exit. Bound real elbow speed over the greeting, not the walk.
    for name,side in (('$lead','left'),('traveller','right')):
        elbow=[values(r,side+'_elbow') for r in rows if r['name']==name and 2<=float(r['time_s'])<=4.6]
        assert len(elbow)>70 and max(math.dist(a,b) for a,b in zip(elbow,elbow[1:]))<.045
    _,fine=render(pair,'elbows',313,'--time','2.0',fps=120)
    for name,side in (('$lead','left'),('traveller','right')):
        elbow=[values(r,side+'_elbow') for r in fine if r['name']==name]
        assert len(elbow)==313 and max(math.dist(a,b) for a,b in zip(elbow,elbow[1:]))<.013
    looks=[gaze(r) for r in rows if float(r['attention'])==1]
    assert len(looks)>60 and max(looks)<.5,(len(looks),max(looks))
    print('Full-weight eye targeting, max geometric error',max(looks),'degrees')
    gap=out/'contact.csv'
    render(pair,'touch',49,'--time','3.06','--palm-audit',gap,fps=240)
    with gap.open() as f:
        samples=[r for r in csv.DictReader(f) if r['a_side']=='left' and r['b_side']=='right' and r['gap_mm']]
    best=min(samples,key=lambda r:float(r['gap_mm']))
    assert abs(float(best['time_s'])-3.16)<.025 and abs(float(best['gap_mm']))<1
    assert float(best['opposition'])>.97 and int(best['within_mm2'])>=90
    assert max(float(r['peak_overlap_mm']) for r in samples)<1
    print('Closest sampled palm gap',best['gap_mm'],'mm at',best['time_s'])
    # Reject bad IR independently of the TypeScript front end.
    for key,change,error in [
        ('duplicate',lambda c:c['roles'].append(c['roles'][0]),'duplicate actor'),
        ('unknown',lambda c:c['attention'][0].update(to='unbound'),'Unknown actor'),
        ('overlap',lambda c:c['attention'].append(c['attention'][0]),'overlapping gaze'),
        ('global',lambda c:c['roles'][0]['tracks'][0].update(target='camera.fov'),'Only actor tracks')]:
        data=json.loads(pair.read_bytes())
        change(data['cast'])
        path=file(key,'.ir.json')
        path.write_text(json.dumps(data),encoding='utf8')
        run('node','authoring/build.mjs','--verify',path,reject='Studio IR')
        run(args.studio.resolve(),'--headless','--program',path,'--frames','1','--size','384x216',reject=error)
    print('Both compilers rejected bad cast links, duplicate writers and invading tracks')

if args.out:
    args.out.mkdir(parents=True,exist_ok=False)
    check(args.out.resolve())
else:
    with tempfile.TemporaryDirectory(prefix='cast-',dir=WORK) as tmp:
        check(Path(tmp))
