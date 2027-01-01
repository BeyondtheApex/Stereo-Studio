"""Resolve the same point on a rotating rigid body in hands, cameras and eyes."""
import argparse
import copy
import csv
import json
import math
import os
import subprocess
import tempfile
from pathlib import Path

ROOT=Path(__file__).resolve().parents[2]
WORK=Path(os.environ.get('FRAME_WORK',ROOT.parent/'engine-work'))

def run(*argv,reject=None):
    result=subprocess.run(argv,cwd=ROOT,encoding='utf8',errors='replace',capture_output=True,timeout=200)
    text=result.stdout+result.stderr
    if reject:
        assert result.returncode and reject in text,(reject,text)
    else:assert result.returncode==0,text
    return text

def rows(path):
    with path.open(encoding='utf-8-sig') as f:return list(csv.DictReader(f))

def v(r,key=''):
    return [float(r[key+i]) for i in 'xyz']

def add(a,b,k=1):
    return [x+k*y for x,y in zip(a,b)]

def cross(a,b):
    return [a[i-2]*b[i-1]-a[i-1]*b[i-2] for i in range(3)]

def rotate(q,p):
    u=q[:3]
    return add(p,cross(u,add(cross(u,p),p,q[3])),2)

def close(x,y,tol=1e-5):
    assert math.dist(x,y)<tol,(x,y,math.dist(x,y))

def test(root,studio):
    path=root/'targets.ir.json'
    run('node','authoring/build.mjs','tests/authoring/body-targets.ts','--out',path)
    script=json.loads(path.read_bytes())
    def write(name,ir):
        p=root/(name+'.ir.json')
        p.write_text(json.dumps(ir),encoding='utf8')
        return p
    def capture(name,count,fps,*opts,file=path,inspect=True):
        def dst(ext):return root/(name+ext)
        cmd=[studio,'--program',file,'--headless','--validate','--profile','--prewarm','--size','480x270',
             '--frames',str(count),'--fps',str(fps),'--rate','120','--metrics',dst('.csv'),
             '--actors',dst('-actors.csv'),*opts]
        if inspect:cmd+=['--bodies',dst('-bodies.csv')]
        log=run(*cmd)
        dst('.log').write_text(log,encoding='utf8')
        assert 'Vulkan errors=0 warnings=0' in log and 'missing=0' in log,log
        metrics=rows(dst('.csv'))
        actors=rows(dst('-actors.csv'))
        assert len(actors)==len(metrics)==count
        return metrics,actors,rows(dst('-bodies.csv')) if inspect else []
    fixed=script['world']['instances'][1]
    center=add(fixed['center'],rotate(fixed['rotation'],[0,.025,.018]))
    def verify(data):
        metrics,actors,objects=data
        assert len(objects)==len(actors)
        moving=0
        worst=0
        for m,r,o in zip(metrics,actors,objects):
            assert m['frame']==r['frame']==o['frame'] and m['tick']==r['tick']==o['tick']
            assert o['body']=='3' and r['attention']=='1'
            t=float(r['animation_s'])
            if r['left_reach']=='1':
                moving+=1
                assert .62-1e-6<=t<=1.4+1e-6
                tip=add(v(o),rotate(v(o,'q')+[float(o['qw'])],[.054,.038,-.035]))
                close(v(r,'target_'),tip)
                close(v(r,'left_goal_'),tip)
                pivot=add(tip,add(center,tip,-1),.2)
                close(v(r,'camera_pivot_'),pivot)
                eye=v(r,'camera_eye_')
                def depth(p):return sum(a*b for a,b in zip(add(p,eye,-1),add(pivot,eye,-1)))/math.dist(pivot,eye)
                assert abs(float(r['convergence_m'])-depth(tip))<1e-5
                assert abs(float(r['focus_m'])-depth(add(v(o),[0,.005,.07])))<1e-5
                worst=max(worst,math.dist(v(r,'target_'),tip))
            elif t<.62-1e-6 or t>=1.52:close(v(r,'target_'),center)
            else:assert 1.4-1e-6<=t or abs(t-.62)<1.e-6,(t,r)
        assert moving>0
        return moving,worst
    slow=capture('scheduled',76,30)
    print('30 Hz moving samples and maximum discrepancy [m]',verify(slow))
    m,a,_=slow
    assert any(int(r['host_steps']) for r in m) and any(int(r['device_steps']) for r in m)
    assert all(int(r['host_steps'])<=1 for r in m)
    assert any(int(r['target_pose_reads']) for r in m)
    assert all(int(r['target_pose_reads'])<=1 and int(r['target_host_bytes'])==28*int(r['target_pose_reads']) for r in m)
    assert sum(int(r['unpublished_steps']) for r in m)==225
    assert all(r['host_steps']=='0' for r in m if .075<float(r['time_s'])<.48)
    assert all(r['host_steps']=='1' for r in m if 1.421<float(r['animation_s'])<1.48)
    # Diagnostics may explicitly inspect DeviceOnly poses. They must not
    # change the pose or publication selected by the ordinary renderer.
    fast=capture('workers',76,30,'--workers','4','--parallel-frame',inspect=False)
    assert a==fast[1]
    full=capture('host',76,30,'--host-state')
    print('Every step observable',verify(full))
    for i,j in zip(a,full[1]):
        for key in ['target_','left_goal_','camera_pivot_','left_palm_']:close(v(i,key),v(j,key),.0001)
    # Same-tick forward/reverse extremum, visible only to a faster consumer.
    high=capture('retime',17,240,'--time',str(57/120))
    print('Subtick turn-around',verify(high))
    middle=[(m,r) for m,r in zip(*high[:2]) if r['tick']=='60']
    assert len(middle)==2 and middle[0][0]['host_steps']=='1' and middle[1][0]['sim_steps']=='0'
    assert [r['left_reach'] for _,r in middle]==['0','1']
    assert [m['target_pose_reads'] for m,_ in middle]==['0','1']
    assert sum(int(m['target_pose_reads']) for m in high[0])==1
    # The low endpoint is required by the next tick even though its own
    # display time never touches a moving target. Only the visible midpoint
    # consumes both packed transforms. Velocities remain untouched.
    blended=capture('retime-blend',17,240,'--time',str(57/120),'--interpolate-physics',inspect=False)
    midpoint=[r for r in blended[0] if r['tick']=='60']
    assert [m['target_pose_reads'] for m in midpoint]==['0','2']
    assert midpoint[-1]['sim_display_match']=='1' and abs(float(midpoint[-1]['sim_display_fraction'])-.5)<1e-5
    assert sum(int(r['target_host_bytes']) for r in blended[0])==56
    seek=capture('reverse',13,60,'--time','1.75')
    print('Reverse seek',verify(seek))
    # A solid obstacle is directly available even when the solver is absent.
    still=copy.deepcopy(script)
    still['world']['instances']=[fixed]
    still['world'].pop('drives')
    still['cast']['attention']=still['cast']['attention'][:1]
    del still['cast']['direction']
    stationary=capture('still',6,30,file=write('still',still),inspect=False)
    for m,r in zip(*stationary[:2]):
        assert int(m['sim_steps'])==0
        close(v(r,'target_'),center)
    print('Static binding needs no simulation')
    for label,field,extra,native,ts in [
        ('unknown','target',{'body':'other'},'Unknown direction body','direction body'),
        ('no-hand','target',{'body':'$hand'},'Unknown direction body','direction body'),
        ('no-prop','target',{'body':'$prop'},'Unknown direction body','direction body'),
        ('visual','pivot',{'body':'lamp'},'requires a physical body','direction body'),
        ('part','pivot',{'body':'@part.3'},'requires a physical body','direction body'),
        ('axes','pivot',{'space':'palm'},'Invalid body space','direction body space'),
        ('conflict','target',{'actor':'$lead'},'Unknown direction field','direction fields'),
        ('gaze','gaze',{'point':'eyes'},'Ambiguous gaze target','unknown or self gaze'),
    ]:
        ir=copy.deepcopy(script)
        d=ir['cast']['direction']
        dst={'target':d['reaches'][0]['target'],'pivot':d['framing'][0]['pivot'],'gaze':ir['cast']['attention'][1]}[field]
        dst.update(extra)
        bad=write('invalid-'+label,ir)
        run('node','authoring/build.mjs','--verify',bad,reject=ts)
        run(studio,'--program',bad,'--headless','--frames','1',reject=native)
    print('Both readers rejected eight malformed links')

if __name__=='__main__':
    cli=argparse.ArgumentParser()
    cli.add_argument('--out',type=Path)
    cli.add_argument('--studio',type=Path,default=WORK/'build/studio/bin/studio.exe')
    args=cli.parse_args()
    if args.out:
        args.out.mkdir(parents=True,exist_ok=False)
        test(args.out.resolve(),args.studio.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='body-targets-') as dst:test(Path(dst),args.studio.resolve())
