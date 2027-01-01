"""Validate the compiled reach graph, live hand ownership and stereo framing."""
import argparse
import copy
import csv
import json
import math
import os
from pathlib import Path
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[2]
WORK=Path(os.environ.get('FRAME_WORK',ROOT.parent/'engine-work'))

def run(*args,reject=None):
    r=subprocess.run(args,cwd=ROOT,capture_output=True,encoding='utf8',errors='replace',timeout=180)
    log=r.stdout+r.stderr
    if reject:
        assert r.returncode and reject in log,(reject,log)
    else:
        assert r.returncode==0,log
    return log

def vec(row,name):
    return tuple(float(row[name+'_'+axis]) for axis in 'xyz')

def mix(a,b,w=.5):
    return tuple(x+(y-x)*w for x,y in zip(a,b))

def dot(a,b):
    return sum(x*y for x,y in zip(a,b))

def sub(a,b):
    return tuple(x-y for x,y in zip(a,b))

def cross(a,b):
    return tuple(a[i-2]*b[i-1]-a[i-1]*b[i-2] for i in range(3))

def palm(row,arm,offset):
    f=vec(row,arm+'_fingers')
    n=vec(row,arm+'_normal')
    axes=(cross(f,n),f,n)
    return tuple(x+dot(offset,col) for x,col in zip(vec(row,arm+'_palm'),zip(*axes)))

def depth(row,point):
    eye=vec(row,'camera_eye')
    axis=sub(vec(row,'camera_pivot'),eye)
    return dot(sub(point,eye),axis)/math.hypot(*axis)

def rows(p):
    with p.open(encoding='utf-8-sig') as src:return list(csv.DictReader(src))

def check(root,exe):
    program=root/'sundial.ir.json'
    run('node','authoring/build.mjs','creation/sundial.ts','--out',program)
    film=json.loads(program.read_bytes())
    cue=film['cast']['direction']['reaches'][0]
    def path(ir,name):
        p=root/(name+'.ir.json')
        p.write_text(json.dumps(ir),encoding='utf8')
        return p
    def play(name,ir,count,*args,fps=60):
        csvfile=root/(name+'-actors.csv')
        log=run(exe,'--headless','--validate','--size','448x252','--fps',str(fps),
                '--actors',csvfile,'--program',path(ir,name),'--frames',str(count),*args)
        (root/(name+'.log')).write_text(log,encoding='utf8')
        assert 'Vulkan errors=0 warnings=0' in log,log
        data=rows(csvfile)
        assert len(data)==2*count
        return list(zip(data[::2],data[1::2]))
    # Each eye sees the same world-space target. Measure closest triangle
    # separation on the actual deformed mesh independently of the control error.
    mesh=root/'surfaces.csv'
    pairs=play('contact',film,153,'--time','2.88','--mesh-audit',mesh,'--workers','4','--parallel-frame',fps=120)
    surface=rows(mesh)
    assert surface and not any(int(r['intersections']) for r in surface)
    gaps={int(r['frame']):float(r['gap_mm']) for r in surface if r['name']=='$lead' and r['hand']=='left'
          and r['other']=='traveller' and r['section']=='hand' and r['side']=='right'}
    active=[]
    transfers=0
    for lead,other in pairs:
        w=float(lead['left_reach'])
        if w==1:
            p=palm(other,'right',cue['target']['offset'])
            assert math.dist(p,vec(lead,'left_goal'))<2e-6
            assert math.dist(p,vec(lead,'left_palm'))<3e-6
            active.append(gaps[int(lead['frame'])])
        t=float(lead['animation_s'])
        if 3.17<t<3.56:
            for x,y,arm,h in ((lead,other,'right',.079),(other,lead,'left',.074)):
                assert math.dist(vec(x,'target'),palm(y,arm,[0,h,0]))<2e-6
        if 3.57<t<3.86:
            eye=vec(other,'eyes')
            start=sub(palm(lead,'left',[0,.074,0]),eye)
            finish=sub(vec(lead,'eyes'),eye)
            actual=sub(vec(other,'target'),eye)
            u=(t-3.57)/.29
            w=u*u*(3-2*u)
            def angle(a,b):
                return math.atan2(math.hypot(*cross(a,b)),dot(a,b))
            assert abs(angle(start,actual)-angle(start,finish)*w)<3e-4
            assert abs(math.hypot(*actual)-((1-w)*math.hypot(*start)+w*math.hypot(*finish)))<1e-4
            transfers+=1
        if 3.17<t<3.61:
            a=vec(lead,'left_palm')
            b=vec(other,'right_palm')
            center=mix(a,b)
            assert math.dist(vec(lead,'camera_pivot'),sub(center,[0,.012,0]))<1e-6
            for key in ('focus_m','convergence_m'):
                assert abs(depth(lead,b)-float(lead[key]))<2e-6 and lead[key]==other[key]
    assert transfers>=34
    assert len(active)>=70 and min(active)>0 and max(active)<1.5
    print('Moving hand contact, frames',len(active),'range in mm',min(active),max(active))
    # Animation time may run backwards. The matching samples have to be
    # independent of seek direction, previous gaze, previous camera and jobs.
    loop=copy.deepcopy(film)
    loop['sequence']={'version':1,'time':[{'at':0,'animation':3.25},{'at':.25,'animation':3.5},
                                          {'at':.5,'animation':3.25}]}
    back=play('reverse',loop,31,'--workers','0')
    for a,b in zip(back,reversed(back)):
        for x,y in zip(a,b):
            for k in x.keys()-{'time_s','tick','frame','name'}:
                assert abs(float(x[k])-float(y[k]))<1e-5,(k,x[k],y[k])
    still=play('seek',film,1,'--time','3.25','--workers','4','--parallel-frame')[0]
    for a,b in zip(back[0],still):
        for key in ['left_palm','right_palm','left_goal','camera_pivot','camera_eye','eyes']:
            assert math.dist(vec(a,key),vec(b,key))<2e-6
    hold=play('end-hold',film,3,'--time','8.83')
    for a,b in hold[1:]:
        assert float(a['animation_s'])==film['duration']
        center=mix(vec(a,'eyes'),vec(b,'eyes'))
        assert math.dist(vec(a,'camera_pivot'),sub(center,[0,.56,0]))<1e-6
    assert math.dist(vec(hold[0][0],'camera_pivot'),vec(hold[1][0],'camera_pivot'))<.002
    # Keep the current owner in control. A missing required device does not
    # silently transfer an arm to an authored constraint.
    for owner in ('replay','unavailable'):
        ir=copy.deepcopy(film)
        control={'ownership':[{'at':3,'until':3.6,'owner':owner}]}
        if owner=='replay':
            control['replay']=[{'at':3.01,'position':[.253,1.262,.28],'grip':False}]
        ir['sequence']={'version':1,'left':control}
        sample=play(owner,ir,1,'--time','3.25')[0][0]
        assert float(sample['left_reach'])==-1
        ir['cast']['direction']['reaches']=[]
        plain=play(owner+'-without-link',ir,1,'--time','3.25')[0][0]
        for k in ('left_palm','left_wrist','left_normal','left_elbow'):
            assert vec(sample,k)==vec(plain,k)
        assert math.dist(vec(sample,'left_palm'),vec(sample,'left_goal'))>.02
        if owner=='replay':
            assert math.dist(vec(sample,'left_palm'),[.253,1.262,.28])<1e-5
    # A transitive dependency runs within one sample even if supplied in
    # reverse order. Reverse the leader at the exact boundary. Omit attention.
    dep=copy.deepcopy(film)
    dep['cast']['attention']=[]
    a={'actor':'$lead','hand':'left','start':3,'end':3.5,
       'target':{'actor':'traveller','point':'rightHand','offset':[.09,0,0]}}
    b={'actor':'traveller','hand':'right','start':3,'end':3.5,
       'target':{'actor':'traveller','point':'rightShoulder','space':'actor','offset':[-.043,.06,.34]}}
    c={'actor':'traveller','hand':'right','start':3.5,'end':4,
       'target':{'actor':'$lead','point':'leftWrist','offset':[-.09,0,0]}}
    dep['cast']['direction']={'reaches':[a,c,b]}
    linear=play('chain',dep,3,'--time','3.375',fps=8)
    x,y=linear[0]
    assert math.dist(sub(vec(x,'left_goal'),vec(y,'right_palm')),[.09,0,0])<1e-6
    yaw=float(y['yaw'])
    expected=[-.043*math.cos(yaw)+.34*math.sin(yaw),.06,.043*math.sin(yaw)+.34*math.cos(yaw)]
    assert math.dist(sub(vec(y,'right_goal'),vec(y,'right_shoulder')),expected)<2e-6
    for x,y in linear[1:]:
        assert float(x['left_reach'])==0 and float(y['right_reach'])==1
        assert math.dist(sub(vec(y,'right_goal'),vec(x,'left_wrist')),[-.09,0,0])<2e-6
    print('Seek, reverse, hand ownership, dependencies and half-open intervals verified')
    # Malformed records must also fail when bypassing the TypeScript frontend.
    for name,mutate,error in [
        ('cycle',lambda r:r['reaches'].append(dict(c,start=3.31)),'Cyclic reach'),
        ('overlap',lambda r:r['reaches'].append(cue),'Overlapping reaches'),
        ('actor',lambda r:r['reaches'][0].update(actor='unknown'),'Unknown actor'),
        ('point',lambda r:r['reaches'][0]['target'].update(point='head'),'cast.direction.reaches[0].target.point'),
        ('space',lambda r:r['reaches'][0]['target'].update(point='eyes'),'Invalid landmark space'),
        ('weight',lambda r:r['reaches'][0].update(weight=True),'cast.direction.reaches[0].weight'),
        ('rotation',lambda r:r['reaches'][0].update(rotation=[1,0,0,1]),'Invalid relative orientation'),
        ('interval',lambda r:r['reaches'][0].update(fadeIn=4),'direction interval'),
        ('framing',lambda r:r['framing'].append(r['framing'][0]),'Framing intervals'),
        ('mix',lambda r:r['framing'][0].update(mix=.25),'Mix requires'),
        ('unknown',lambda r:r.update(follow=[]),'cast.direction.follow')
    ]:
        ir=copy.deepcopy(film)
        mutate(ir['cast']['direction'])
        p=path(ir,'invalid-'+name)
        run('node','authoring/build.mjs','--verify',p,reject='direction')
        run(exe,'--headless','--program',p,'--frames','1',reject=error)
    for name,i,update,error in [
        ('first-transition',0,dict(transition=.1),'Invalid gaze transition'),
        ('seam',2,dict(fadeIn=.1),'Invalid gaze transition'),
        ('gap',2,dict(start=2.51),'Invalid gaze transition'),
        ('invalid-origin',1,dict(space='palm'),'Invalid landmark space')
    ]:
        ir=copy.deepcopy(film)
        ir['cast']['attention'][i].update(update)
        p=path(ir,'invalid-'+name)
        run('node','authoring/build.mjs','--verify',p,reject='transition' if i!=1 else 'space')
        run(exe,'--headless','--program',p,'--frames','1',reject=error)
    print('15 malformed records rejected by both loaders')

if __name__=='__main__':
    p=argparse.ArgumentParser()
    p.add_argument('--out',type=Path)
    p.add_argument('--studio',type=Path,default=WORK/'build/studio/bin/studio.exe')
    args=p.parse_args()
    if args.out:
        args.out.mkdir(parents=True,exist_ok=False)
        check(args.out.resolve(),args.studio.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='direction-') as root:
            check(Path(root),args.studio.resolve())
