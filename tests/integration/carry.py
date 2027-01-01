"""Check support forces, support selection, loss of support and observation overhead."""
import argparse
import copy
import json
import statistics
import tempfile
from pathlib import Path
from body_targets import WORK, rows, run

RATE=120
GRAVITY=9.81


def check(root,studio):
    project=root/'load.ir.json'
    run('node','authoring/build.mjs','tests/authoring/carry-load.ts','--out',project)
    spec=json.loads(project.read_bytes())
    instances=spec['world']['instances']
    assert [o['name'] for o in instances[:3]]==['tray','left','right']
    assert {d['body'] for d in spec['world']['drives']}=={'left','right'}

    def play(name,data,ticks=720,trace=True,fps=120,cpu=False,reject=None):
        path=root/(name+'.ir.json')
        path.write_text(json.dumps(data),encoding='utf8')
        metrics=root/(name+'.csv')
        bodies=root/(name+'-bodies.csv')
        forces=root/(name+'-joints.csv')
        inputs=['--joints',forces,'--bodies',bodies] if trace else []
        if cpu:inputs.append('--cpu')
        n=ticks*fps//RATE+1
        log=run(studio,'--headless','--no-capture','--validate','--prewarm','--prewarm-frames',
                '--size','448x252','--shadow','512','--rate',str(RATE),'--fps',str(fps),'--frames',str(n),
                '--profile','--program',path,'--metrics',metrics,*inputs,reject=reject)
        if reject:
            run('node','authoring/build.mjs','--verify',path,reject=reject.replace('.', '/'))
            return
        (root/(name+'.log')).write_text(log,encoding='utf8')
        assert 'Vulkan errors=0 warnings=0' in log and 'errors=0 warnings=0 sdk_' in log,log
        m=rows(metrics)
        assert len(m)==n and [int(x['tick']) for x in m]==[i*RATE//fps for i in range(n)]
        if not cpu:
            assert not any(int(x['host_steps']) or int(x['target_host_bytes']) for x in m)
        if not trace:return m
        r=rows(forces)
        assert all(x['source']=='body' and x['observed']=='1' and x['body'] in ('2','3') for x in r)
        assert len({(x['body'],x['tick']) for x in r})==len(r)
        pos=[x for x in rows(bodies) if x['body']=='1']
        assert len(pos)==n
        return m,pos,r

    def load(r,first=252,last=347):
        window=[float(x['fy']) for x in r if first<=int(x['tick'])<=last]
        assert len(window)==2*(last-first+1)
        return 2*statistics.mean(window)

    def close(a,b,eps=1.e-6):
        assert abs(a-b)<eps,(a,b,eps)

    def same(a,b,eps=1.e-6):
        assert len(a)==len(b)
        for x,y in zip(a,b):
            for k in ['pelvis_dx','pelvis_dy','pelvis_dz','tilt_x','tilt_y','tilt_z','support_margin']:
                close(float(x[k]),float(y[k]),eps)

    active,tray,joints=play('active',spec)
    assert len(joints)==1438
    first=tray[0]
    assert float(tray[300]['y'])-float(first['y'])>.145
    close(float(tray[-1]['y']),float(first['y']),.002)
    close(float(tray[-1]['z'])-float(first['z']),.70,.01)
    close(load(joints),sum(o['mass'] for o in instances[:3])*GRAVITY,.03)
    assert float(active[336]['pelvis_dy'])<-.002
    print('Loaded N',load(joints),'last z',tray[-1]['z'],flush=True)

    empty=copy.deepcopy(spec)
    empty['world']['instances'][0]['center'][0]=1.2
    _,_,supports=play('empty',empty,360)
    close(load(joints)-load(supports),instances[0]['mass']*GRAVITY,.03)
    print('Tare N',load(supports),'added N',load(joints)-load(supports),flush=True)

    # Same target keys up to the very same fixed tick. Release just one
    # actuator, keeping the tray and both palm bodies in the simulation.
    for body,sign in [('left',-1),('right',1)]:
        one=copy.deepcopy(spec)
        lane=next(d for d in one['world']['drives'] if d['body']==body)
        lane['end']=3
        lane['keys']=[k for k in lane['keys'] if k['t']<=3]
        response,fallen,reports=play('release-'+body,one,410)
        same(response[:360],active[:360])
        for i in range(360):
            for k in ['x','y','z','qx','qy','qz','qw']:close(float(fallen[i][k]),float(tray[i][k]),1.e-5)
        assert float(fallen[392]['qz'])*sign>.28 and float(fallen[392]['y'])<1.09
        assert sum(int(x['tick'])>=360 for x in reports)==51
        print(body,'released. Tray z-rotation sine half-angle',fallen[392]['qz'],flush=True)

        single=copy.deepcopy(spec)
        single['sequence']['support']['reaction']['drives']=[body]
        full,_,_=play('trace-'+body,single,360)
        hot=play('select-'+body,single,360,False)
        assert sum(int(x['px_joint_reports']) for x in hot)==360
        same(full,hot)
        assert float(hot[336]['tilt_z'])*sign>.001
        close(2*float(hot[336]['pelvis_dy']),float(active[336]['pelvis_dy']),.0001)

    # Four fixed steps per display, then the CPU reference. Only compare
    # the physical response envelope across different solver backends.
    decimated=play('30Hz',spec,720,False,30)
    same(decimated,active[::4])
    assert sum(int(x['px_joint_reports']) for x in decimated)==1438
    cpu=play('cpu',spec,720,False,60,True)
    for i in [135,150,168]:
        close(float(cpu[i]['tilt_x']),float(active[i*2]['tilt_x']),.001)
        close(float(cpu[i]['pelvis_dy']),float(active[i*2]['pelvis_dy']),.0002)
    off=copy.deepcopy(spec)
    off['sequence']['support']['coupling']=0
    disabled=play('disabled',off,360,False)
    assert not any(float(x['pelvis_dy']) or int(x['px_joint_reports']) for x in disabled)

    for key,names,reason in [('duplicate',['left','left'],'unique support drives'),
                             ('undriven',['tray'],'translation drive'),
                             ('empty',[],'sequence.support.reaction.drives'),
                             ('torque',['left'],'translation drive'),
                             ('double',['left'],'already includes payload')]:
        bad=copy.deepcopy(spec)
        support=bad['sequence']['support']
        support['reaction']['drives']=names
        if key=='torque':bad['world']['drives'][0]['maxForce']=0
        if key=='double':support['holdMass']=.68
        play('bad-'+key,bad,0,False,reject=reason)
    print('Selected reaction, no double loading, multi-step presentation and validation passed')


if __name__=='__main__':
    p=argparse.ArgumentParser()
    p.add_argument('--studio',type=Path,default=WORK/'build/studio/bin/studio.exe')
    p.add_argument('--out',type=Path)
    args=p.parse_args()
    if args.out:
        args.out.mkdir(exist_ok=False,parents=True)
        check(args.out.resolve(),args.studio.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='carry-') as d:
            check(Path(d),args.studio.resolve())
