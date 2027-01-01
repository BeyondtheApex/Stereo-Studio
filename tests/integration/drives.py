"""Public TS -> validated IR -> fixed drive/feedback -> real stereo and diagnostics."""
import argparse
import csv
import json
import math
import os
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
        assert r.returncode and reject.lower() in text.lower(),(reject,text)
    else:
        assert not r.returncode,text
    return text

def coords(row,prefix):
    return [float(row[prefix+i]) for i in 'xyz']

def check(out):
    def file(tag,ext):return out/(tag+ext)
    def read(tag,ext='.csv'):
        with file(tag,ext).open() as stream:
            rows=list(csv.DictReader(stream))
        assert rows and all(None not in r and None not in r.values() for r in rows)
        return rows
    def build(src,tag):
        path=file(tag,'.ir.json')
        run('node','authoring/build.mjs',src,'--out',path)
        return path
    def draw(ir,tag,seconds,*extra,rate=120,fps=30,inspect=True):
        frames=math.ceil(fps*seconds)+1
        audit=['--joints',file(tag,'-joints.csv'),'--bodies',file(tag,'-bodies.csv')] if inspect else []
        log=run(args.studio.resolve(),'--headless','--validate','--prewarm','--profile','--program',ir,
            '--size','496x280','--metrics',file(tag,'.csv'),'--events',file(tag,'-events.jsonl'),
            '--fps',str(fps),'--frames',str(frames),'--rate',str(rate),*audit,*extra)
        assert 'Vulkan errors=0 warnings=0' in log and 'missing=0' in log,log
        file(tag,'.txt').write_text(log,encoding='utf8')
        metrics=read(tag)
        assert len(metrics)==frames
        return metrics
    scene=build('tests/authoring/drives.ts','fixture')
    for rate in (60,120,240):
        tag=f'drive{rate}'
        m=draw(scene,tag,3,rate=rate)
        rows=read(tag,'-joints.csv')
        samples={(int(r['tick']),int(r['body'])):r for r in rows}
        assert len(samples)==len(rows)
        assert all(r['source']=='body' and int(r['observed'])==1 for r in rows)
        for r in rows:
            assert max(map(abs,coords(r,'f')))<=float(r['max_force'])+.005,r
            assert math.hypot(*coords(r,'t'))<=float(r['max_torque'])+.002,r
        assert len(rows)==int(rate*5.5)-1
        assert all(int(r['px_joint_reports'])>0 for r in m[1:])
        def at(t,b):return samples[round(t*rate),b]
        for t,x,u in [(.25,-.22,.8),(1.25,.38,0),(1.75,.18,-.8),(2.875,-.42,0)]:
            s=at(round(t*rate)/rate,1)
            assert abs(float(s['target_x'])-x)<.008 and abs(float(s['vx'])-u)<1e-4,s
        assert abs(float(at(.5,3)['wy'])-1)<1e-5
        assert abs(float(at(1.25,3)['wy']))<1e-5
        assert abs(float(at(2,3)['target_y'])-1.28)<1e-5
        assert abs(float(at(2.25,3)['target_y'])-1.39)<1e-5
        assert (round(2.5*rate),3) not in samples
        bodies=read(tag,'-bodies.csv')
        cart=[r for r in bodies if r['body']=='1']
        wheel=[r for r in bodies if r['body']=='3']
        # Motor keeps pulling while a solid barrier blocks the cart. After
        # the animation reverses, the device must carry it back again.
        assert -.10<max(float(r['x']) for r in cart)<-.065
        assert float(at(1.25,1)['fx'])>8.8
        assert abs(float(cart[-1]['x'])+.42)<.028
        assert float(wheel[-1]['y'])<.6
        assert float(wheel[-1]['vy'])<-3.8
        print('Fixed Hz',rate,'reports',len(rows),'barrier x',max(float(r['x']) for r in cart),flush=True)

    # Observe only on demand. The same program runs without host pose data.
    silent=draw(scene,'device',3,inspect=False)
    assert all(int(r['host_steps'])==0 and int(r['px_joint_bytes'])==0 and int(r['px_joint_reports'])==0
               and int(r['px_host_bytes'])==0 for r in silent[1:])
    assert all(int(r['device_steps'])==1 and int(r['unpublished_steps'])==3 for r in silent[1:])
    print('Default publication, zero host or joint bytes across',len(silent)-1,'display intervals',flush=True)
    cpu=draw(scene,'cpu',3,'--cpu')
    assert int(cpu[-1]['tick'])==360
    assert abs(float(read('cpu','-bodies.csv')[-2]['x'])+.42)<.028
    # Exercise rejection in the binary, without relying on the TypeScript front end.
    for key,change,error in [
        ('duplicate',lambda w:w['drives'].append(w['drives'][0]),'Overlapping drive'),
        ('static',lambda w:w['drives'][0].update(id=2,body='stop'),'static drive body'),
        ('mixed',lambda w:w['drives'].append(dict(w['drives'][0],clock='physics')),'single clock'),
        ('badQuat',lambda w:w['drives'][1]['keys'][1].update(rotation=[0,0,0,0]),'normalized'),
        ('badPart',lambda w:w['instances'][-1]['parent'].update(id=2,body='stop'),'invalid dynamic parent'),
        ('noAxis',lambda w:w['drives'][1].update(maxTorque=0,maxForce=0),'force or torque')]:
        data=json.loads(scene.read_bytes())
        change(data['world'])
        file(key,'.ir.json').write_text(json.dumps(data),encoding='utf8')
        run(args.studio.resolve(),'--program',file(key,'.ir.json'),'--headless','--size','128x80',
            '--frames','1',reject=error)
    film=build('creation/magnet.ts','film')
    trace=draw(film,'magnet',6.35,'--probes',file('magnet','-pose.csv'),'--sequence',out/'stereo')
    assert len(list((out/'stereo').glob('*.png')))==384
    events=[json.loads(s) for s in file('magnet','-events.jsonl').read_text().splitlines()]
    assert [(e['type'],e['tick']) for e in events if e['type'] in ('grab','release')]==[('grab',101),('release',368)]
    assert sum(e['type']=='touch' for e in events)==1
    grip=[r for r in read('magnet','-joints.csv') if r['source']=='grip' and int(r['observed'])]
    assert [int(r['tick']) for r in grip]==list(range(101,368))
    assert all(r['body']=='0' for r in grip)
    assert abs(float(grip[210-101]['fy'])+.18*9.81)<.1
    assert float(grip[312-101]['fx'])>4
    pose=read('magnet','-pose.csv')
    assert max(abs(float(r['hand_ball_gap_m'])) for r in pose if r['grabbed']=='1')<.0015
    assert min(float(r['hand_table_gap_m']) for r in pose)>-.001
    assert not any(int(r[k]) for k in ('ball_inside_count','table_inside_count','body_table_inside_count') for r in pose)
    def speed(landmark):
        return max(math.dist(coords(a,landmark),coords(b,landmark)) for a,b in zip(pose[90:100],pose[91:101]))
    assert speed('palm_')<.028 and speed('elbow_')<.025
    # Entering and leaving support used to lower/raise the hips by 14 mm
    # in one frame and pop a knee 55 mm despite both soles being locked.
    def stance(landmark):
        points=[coords(row,landmark+'_') for row in pose]
        return (max(math.dist(a,b) for a,b in zip(points,points[1:])),
                max(math.dist(a,points[0]) for a in points))
    for bone in ('hips','left_knee','right_knee'):
        peak,travel=stance(bone)
        assert peak<.008 and travel>.00005,(bone,peak,travel)
    for foot in ('left_sole','right_sole'):
        assert stance(foot)[1]<.0001,(foot,stance(foot))
    assert max(abs(float(r['tilt_y'])) for r in trace)>.02
    assert abs(float(trace[-1]['tilt_y']))<.001
    # Same fixed simulation with no diagnostic readers, then at 60 Hz presentation.
    for fps in (30,60):
        repeat=draw(film,f'repeat{fps}',6.35,fps=fps,inspect=False)
        for a,b in zip(trace,repeat[::fps//30]):
            assert a['tick']==b['tick']
            for name in ('hand_','palm_','tilt_','pelvis_d'):
                assert math.dist(coords(a,name),coords(b,name))<.0001,(fps,name,a['tick'],a,b)
        assert sum(int(r['px_joint_reports']) for r in repeat)==len(grip)
    print('Magnet, 192 stereo pairs, 267 fixed grip loads, measured reaction at rest',
          grip[210-101]['fy'],'N. Release palm step',round(speed('palm_')*1000,2),'mm',flush=True)

if args.out:
    out=args.out.resolve()
    out.mkdir(parents=True,exist_ok=False)
    check(out)
else:
    with tempfile.TemporaryDirectory(prefix='studio-drives-') as tmp:check(Path(tmp))
