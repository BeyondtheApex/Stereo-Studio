"""Jointly resolve both arms before consumers of the same actor's eyes or shoulders."""
import argparse
import copy
import json
import math
import tempfile
from pathlib import Path

from body_targets import WORK, add, close, rows, run, v


def same_target(directory, studio, node):
    path=directory/'two-rigs.ir.json'
    run(node,'authoring/build.mjs','tests/authoring/reach-pair.ts','--out',path)
    run(node,'authoring/build.mjs','--verify',path)
    def capture(name,*options):
        def dest(ext):return directory/(name+ext)
        log=run(studio,'--headless','--validate','--prewarm','--program',path,
                '--size','432x244','--frames','121','--fps','60','--rate','120',
                '--actors',dest('-actors.csv'),'--bodies',dest('-bodies.csv'),
                '--views',dest('-eyes.csv'),'--metrics',dest('.csv'),*options)
        dest('.log').write_text(log,encoding='utf8')
        assert 'Vulkan errors=0 warnings=0' in log and 'missing=0' in log,log
        return rows(dest('-actors.csv')),rows(dest('-bodies.csv')),rows(dest('-eyes.csv'))

    actors,bodies,eyes=capture('paired')
    workers,objects,views=capture('paired-workers','--workers','4','--parallel-frame')
    assert len(actors)==242 and len(bodies)==len(eyes)==121
    assert actors==workers and bodies==objects
    for ref,alt in zip(eyes,views,strict=True):
        assert all(ref[k]==alt[k] for k in ('frame','tick','version','epoch','presented'))
        assert math.dist(v(ref,'left_eye_'),v(ref,'right_eye_'))>.03
    spans=[]
    for index,hand in enumerate(('left','right')):
        prefix=hand+'_'
        samples=actors[index::2]
        lengths=None
        clamped=[]
        peak=0
        previous=None
        reached=0
        error=0
        max_angle=0
        for frame,(pose,body,eye) in enumerate(zip(samples,bodies,eyes,strict=True)):
            assert pose['name']==('other' if index else '$lead') and pose['tick']==body['tick']==eye['tick']
            if pose[prefix+'reach']=='0':
                assert pose[prefix+'palm_available']=='0'
                continue
            assert pose[prefix+'reach']==pose[prefix+'palm_available']=='1'
            goal=v(pose,prefix+'goal_')
            close(goal,add(v(body),[0,.04,0]))
            shoulder,elbow,wrist,palm=(v(pose,prefix+p+'_') for p in ('shoulder','elbow','wrist','palm'))
            segments=[math.dist(shoulder,elbow),math.dist(elbow,wrist),math.dist(wrist,palm)]
            if lengths is None:lengths=segments
            close(segments,lengths,.00001)
            a,b,c=segments
            assert min(a,b,c)>.01
            joint=sum((x-z)*(y-z) for x,y,z in zip(shoulder,wrist,elbow))/(a*b)
            assert math.isfinite(joint) and abs(joint)<1
            angle=math.acos(joint)
            max_angle=max(max_angle,angle)
            if previous is not None:peak=max(peak,math.dist(previous,elbow))
            previous=elbow
            bound=lambda k:float(pose[prefix+'palm_'+k])
            residual=math.dist(goal,palm)
            distance=math.dist(goal,shoulder)
            assert abs(bound('error')-residual)<.000002 and abs(bound('distance')-distance)<.000002
            assert bound('minimum')<distance and 0<sum(lengths)-bound('maximum')<.0005
            if distance>bound('maximum'):
                assert bound('saturated')==1 and abs(distance-bound('maximum')-residual)<.00002
                clamped.append(frame)
            else:
                assert bound('saturated')==0 and residual<.00002
                error=max(residual,error)
                reached+=1
        assert clamped and 20<min(clamped)<60<max(clamped)<100 and reached>30
        assert peak<.15 and max_angle<math.pi
        spans.append(sum(lengths))
        print('same object',hand,'lengths',lengths,'saturated frames',clamped[0],clamped[-1],len(clamped),
              'within range',reached,'peak residual [m]',error,'peak elbow step [m]',peak,'max angle',max_angle)
    assert abs(spans[0]-spans[1])>.01


def test(directory, studio, node):
    path=directory/'chain.ir.json'
    run(node,'authoring/build.mjs','tests/authoring/reach-chain.ts','--out',path)
    script=json.loads(path.read_bytes())
    def save(name,obj):
        dst=directory/(name+'.ir.json')
        dst.write_text(json.dumps(obj),encoding='utf8')
        return dst

    def capture(name,count=121,*opts,file=path):
        def dest(ext):return directory/(name+ext)
        log=run(studio,'--headless','--validate','--prewarm','--program',file,
                '--size','432x244','--frames',str(count),'--fps','60','--rate','120',
                '--actors',dest('-actors.csv'),'--bodies',dest('-bodies.csv'),'--metrics',dest('.csv'),*opts)
        dest('.log').write_text(log,encoding='utf8')
        assert 'Vulkan errors=0 warnings=0' in log and 'missing=0' in log,log
        metrics=rows(dest('.csv'))
        actors=rows(dest('-actors.csv'))
        bodies=rows(dest('-bodies.csv'))
        assert len(metrics)==len(bodies)==count and len(actors)==count*2
        maximum=0
        solved=0
        peak=0
        feet=0
        for i,(m,b) in enumerate(zip(metrics,bodies)):
            lead,other=actors[2*i:2*i+2]
            assert lead['name']=='$lead' and other['name']=='other'
            assert m['tick']==lead['tick']==other['tick']==b['tick']
            assert float(lead['reach_assist'])==1 and abs(float(other['reach_assist'])-.8)<1.e-6
            t=float(lead['animation_s'])
            assert int(m['target_pose_reads'])<=1
            if .12<=t<1.86:
                solved+=1
                assert int(m['target_pose_reads'])==1,m
                close(v(other,'left_goal_'),v(lead,'eyes_'))
                close(v(other,'right_goal_'),v(lead,'right_shoulder_'))
                close(v(lead,'left_goal_'),add(v(b),[.167,.04,0]))
                if t<1.41:
                    close(v(lead,'right_goal_'),add(v(b),[-.167,.04,0]))
                else:
                    close(v(lead,'right_goal_'),add(v(lead,'right_sole_'),[-.07,1.21,.4]))
                    feet+=1
                bend=v(lead,'reach_torso_')
                assert math.hypot(bend[0],bend[2])<.49001 and abs(bend[1])<.42001
                peak=max(peak,math.hypot(*bend))
                for side in ('left','right'):
                    maximum=max(maximum,math.dist(v(lead,side+'_goal_'),v(lead,side+'_palm_')))
                    assert math.hypot(*v(lead,'reach_'+side+'_'))<.30001
            else:
                assert lead['right_reach']==lead['left_reach']==other['right_reach']==other['left_reach']=='0'
        print(name,'solved',solved,'own sole',feet,'max radians',peak,'max pose error mm',maximum*1000)
        assert solved and peak>.1 and maximum<.0025
        if count>=120:assert feet>10
        return actors,bodies,metrics

    primary,bodies,_=capture('author')
    permuted=copy.deepcopy(script)
    permuted['cast']['direction']['reaches'].reverse()
    alt=save('reversed',permuted)
    run(node,'authoring/build.mjs','--verify',alt)
    others,objects,_=capture('parallel',121,'--parallel-frame','--workers','4',file=alt)
    assert primary==others and bodies==objects
    # Trigger the reverse time segment by an absolute seek in another process.
    sought,_,_=capture('seek',7,'--time','1.85')
    assert len(sought)==14
    ref={(a['tick'],a['name']):a for a in primary}
    for a in sought:
        expected=ref[a['tick'],a['name']]
        for k in ('left_shoulder_','right_shoulder_','eyes_','left_palm_','right_palm_','reach_torso_'):
            close(v(a,k),v(expected,k),.00005)
    # Either arm can feed back to the trunk, including an otherwise undriven hand.
    def invalid(name,edit,ts,cpp):
        ir=copy.deepcopy(script)
        edit(ir)
        bad=save(name,ir)
        run(node,'authoring/build.mjs','--verify',bad,reject=ts)
        run(studio,'--program',bad,'--headless','--frames','1',reject=cpp)
    for point in ('leftHand','rightShoulder','eyes'):
        def cycle(ir):
            ir['cast']['direction']['reaches'][2]['target']={'actor':'other','point':point}
        invalid('cycle-'+point,cycle,'cyclic hand targets','Cyclic reach targets')
    print('Both readers rejected coupled hand, shoulder and eye cycles')
    same_target(directory,studio,node)


if __name__=='__main__':
    p=argparse.ArgumentParser()
    p.add_argument('--out',type=Path)
    p.add_argument('--node',default='node')
    p.add_argument('--studio',type=Path,default=WORK/'build/studio/bin/studio.exe')
    args=p.parse_args()
    if args.out:
        args.out.mkdir(parents=True,exist_ok=False)
        test(args.out.resolve(),args.studio.resolve(),args.node)
    else:
        with tempfile.TemporaryDirectory(prefix='reach-') as tmp:
            test(Path(tmp),args.studio.resolve(),args.node)
