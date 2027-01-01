"""Check actual skin gaps on both assets, coupled trunk and independent arms."""
import argparse
import copy
import json
import math
import tempfile
from pathlib import Path

from body_targets import WORK, add, close, rows, run, v


def check(root,studio):
    file=root/'reach.ir.json'
    run('node','authoring/build.mjs','tests/authoring/surface-fit.ts','--out',file)
    source=json.loads(file.read_bytes())
    # A malformed command must not truncate the source or corrupt reports.
    for collision in [root/'metrics.csv',file]:
        old=collision.read_bytes() if collision.exists() else None
        run(studio,'--program',file,'--headless','--metrics',root/'metrics.csv','--stage-audit',collision,
            reject='Diagnostic paths must be distinct')
        assert (collision.read_bytes() if collision.exists() else None)==old
    def write(label,ir):
        dst=root/(label+'.ir.json')
        dst.write_text(json.dumps(ir),encoding='utf8')
        return dst
    def capture(label,file,n,*flags):
        def log(ext):return root/(label+ext)
        data=run(studio,'--program',file,'--headless','--validate','--prewarm','--size','432x244',
                 '--fps','60','--rate','120','--frames',str(n),'--actors',log('-actors.csv'),
                 '--solid-audit',log('-solids.csv'),'--metrics',log('.csv'),'--bodies',log('-bodies.csv'),*flags)
        log('.log').write_text(data,encoding='utf8')
        assert 'Vulkan errors=0 warnings=0' in data and 'missing=0' in data,data
        m,a,b,s=(rows(log(k)) for k in ('.csv','-actors.csv','-bodies.csv','-solids.csv'))
        assert len(m)==len(b)==n and len(a)==2*n
        assert all(int(r['target_pose_reads'])<=1 for r in m)
        assert all(float(r['left_plant'])>=0 for r in a)
        for row in a[::2]:
            close(v(row,'left_palm_'),v(row,'camera_pivot_'))
        return a,b,s
    def results(data,check_gaps=True):
        a,b,s=data
        for actor,side,body,gap,limit in [
            ('$lead','right','bar',.35,.025),('$lead','left','bar',.35,.036),
            ('other','right','pad',1.,.025),('other','left','ball',.35,.025)]:
            q=[float(r['gap_mm']) for r in s if r['name']==actor and r['hand']==side
               and r['body_name']==body and r['section']=='hand']
            assert len(q)==len(b)
            shift=[]
            for row in a:
                if row['name']!=actor:continue
                delta=v(row,side+'_surface_')
                shift.append(math.hypot(*delta))
                if check_gaps:close(v(row,side+'_palm_'),add(v(row,side+'_goal_'),delta),.001)
            print(actor,side,body,'gap [mm]',round(min(q),5),round(max(q),5),'travel [mm]',round(1000*max(shift),5))
            if check_gaps:
                assert max(abs(x-gap) for x in q)<.25
                assert .001<max(shift)<=limit+.000001
            else:assert max(shift)==0
    run(studio,'--program',file,'--headless','--digit-audit',file,reject='Diagnostic paths must be distinct')
    no_fit=copy.deepcopy(source)
    for key in no_fit['cast']['direction']['reaches']:del key['surface']
    before=capture('baseline',write('baseline',no_fit),121)
    results(before,False)
    primary=capture('fit',file,121)
    results(primary)
    assert primary[1]==before[1]
    def fingers(label,ir,n,*extra):
        scene=write(label,ir)
        audit=root/(label+'-digits.csv')
        run('node','authoring/build.mjs','--verify',scene)
        a,b,s=capture(label,scene,n,'--digit-audit',audit,*extra)
        digits=rows(audit)
        per_section={}
        for row in digits:
            assert (row['local_step_mm']=='')==(row['frame']=='0')
            key=tuple(row[k] for k in ('name','hand','frame','body'))
            per_section.setdefault(key,{})[row['digit']]=float(row['gap_mm'])
        seen=0
        for row in s:
            if row['section']!='hand':continue
            key=tuple(row[k] for k in ('name','hand','frame','body'))
            parts=per_section[key]
            assert set(parts)=={'palm','thumb','index','middle','ring','little'}
            assert abs(float(row['gap_mm'])-min(parts.values()))<.0001
            seen+=1
        assert seen==len(per_section)
        return a,b,s,digits

    # A whole-hand zero still owns the channel. Check both sides, including
    # roles following the lead and coupled trunk correction.
    authored=copy.deepcopy(source)
    for slot in (authored,*authored['cast']['roles']):
        for tr in slot['tracks']:
            if tr['target'].endswith('Grip'):tr['keys']=[dict(t=0,value=0,ease='linear')]
    base=fingers('bends-off',authored,9)
    for r in authored['cast']['direction']['reaches']:r['surface']['fingers']=1
    assert fingers('bends-zero',authored,9)==base
    # Remove whole-hand controls. Check the independent and shared trunk cases.
    free=copy.deepcopy(authored)
    for slot in (free,*free['cast']['roles']):
        slot['tracks']=[t for t in slot['tracks'] if not t['target'].endswith('Grip')]
    active=fingers('bends-free',free,121)
    assert active[1]==primary[1]
    concurrent=copy.deepcopy(free)
    concurrent['cast']['direction']['reaches'].reverse()
    assert fingers('bends-scheduled',concurrent,121,'--parallel-frame','--workers','4')==active
    for r in concurrent['cast']['direction']['reaches']:r['surface']['fingers']=0
    inactive=fingers('bends-disabled',concurrent,121)
    assert inactive[1]==primary[1]
    def stats(data):
        per_hand={}
        for name,side,body in [('$lead','right','bar'),('$lead','left','bar'),('other','right','pad'),('other','left','ball')]:
            group=[r for r in data if r['name']==name and r['hand']==side and r['body_name']==body]
            clearance=min(float(r['gap_mm']) for r in group)
            pads=sum(r['digit']!='palm' and float(r['gap_mm'])<1 for r in group)
            print(name,side,body,'closest [mm]',round(clearance,4),'pads',pads)
            assert clearance>.30 and not any(int(r['crossings']) for r in group)
            per_hand[name,side]=pads
        return per_hand
    uncurled=stats(inactive[3])
    curled=stats(active[3])
    assert curled['other','left']>=2*121 and curled['other','left']>uncurled['other','left']
    assert curled['other','right']>uncurled['other','right']
    # The role-local envelope multiplies, never replaces, the reach strength.
    relaxed=copy.deepcopy(free)
    for slot in (relaxed,*relaxed['cast']['roles']):
        slot['tracks']+=[dict(target='actor.'+side+'FingerFit',keys=[dict(t=0,value=0,ease='linear')])
                         for side in ('left','right')]
    disabled=fingers('bends-weightless',relaxed,9)
    assert all(x==y[:len(x)] for x,y in zip(disabled,inactive))
    # A keyed index stays open while neighboring fingers remain responsive.
    owned=copy.deepcopy(free)
    owned.setdefault('skeleton',{})['fingers']=[dict(target='left.index',keys=[dict(t=0,value=0,ease='linear')])]
    partial=fingers('bends-owned',owned,15)
    assert partial[1]==primary[1][:15]
    assert partial[3]!=active[3][:len(partial[3])]
    def distance(trace,digit):
        return [float(r['gap_mm']) for r in trace if r['name']=='$lead' and r['hand']=='left'
                and r['digit']==digit and r['body_name']=='bar' and int(r['frame'])<15]
    assert min(distance(partial[3],'index'))>max(distance(active[3],'index'))+.5
    assert sum(distance(partial[3],'middle'))<sum(distance(inactive[3],'middle'))
    replay=copy.deepcopy(free)
    replay['sequence']['ownership']=[{'at':0,'until':2,'owner':'replay'}]
    replay['sequence']['replay']=[{'at':0,'position':[-.26,1.18,.269],'grip':False}]
    blocked=fingers('bends-blocked',replay,9)
    for r in blocked[0][::2]:
        assert float(r['right_reach'])<0
        close(v(r,'right_surface_'),[0]*3)
    # Resolve a reverse seek from the same animation time, with no previous frame.
    reverse=fingers('bends-seek',free,7,'--time','1.85')
    def key(r):return tuple(r[k] for k in ('tick','name','hand','body','digit'))
    by_tick={key(r):float(r['gap_mm']) for r in active[3]}
    assert max(abs(float(r['gap_mm'])-by_tick[key(r)]) for r in reverse[3])<.1

    for a,b in zip(primary[0],before[0]):
        for field in ('right_sole_','left_sole_','right_goal_','left_goal_'):close(v(a,field),v(b,field))
    reversed_order=copy.deepcopy(source)
    reversed_order['cast']['direction']['reaches'].reverse()
    alternate=capture('parallel',write('parallel',reversed_order),121,'--workers','4','--parallel-frame')
    assert primary==alternate
    reverse=capture('seek',file,7,'--time','1.85')
    ref={(a['name'],a['tick']):a for a in primary[0]}
    for a in reverse[0]:
        b=ref[a['name'],a['tick']]
        for field in ('left_palm_','right_palm_','left_surface_','right_surface_'):close(v(a,field),v(b,field),.0001)
    blocked=copy.deepcopy(source)
    blocked['sequence']['ownership']=[{'at':0,'until':2,'owner':'replay'}]
    blocked['sequence']['replay']=[{'at':0,'position':[-.26,1.18,.269],'grip':False}]
    a,_,_=capture('replay',write('replay',blocked),9)
    for row in a[::2]:
        assert float(row['right_reach'])<0
        close(v(row,'right_surface_'),[0]*3)
        close(v(row,'right_palm_'),[-.26,1.18,.269],.001)
        assert math.hypot(*v(row,'left_surface_'))>.001
    bounded=copy.deepcopy(source)
    pin=bounded['cast']['direction']['reaches'][3]
    pin['surface']['travel']=.002
    pin['target']['offset'][1]=.17
    pin['weight']=.5
    a,_,_=capture('bounded',write('bounded',bounded),8)
    for row in a[::2]:
        assert abs(math.hypot(*v(row,'left_surface_'))-.001)<.000002
    print('Independent and joint arms, reverse seek, ownership, travel and unchanged body poses passed')
    for label,patch,ts,cpp in [
        ('gap',{'surface':{'gap':-.001}},'direction/reaches/3/surface/gap','cast.direction.reaches[3].surface.gap'),
        ('fingers',{'surface':{'fingers':1.001}},'direction/reaches/3/surface/fingers','cast.direction.reaches[3].surface.fingers'),
        ('range',{'surface':{'travel':.1001}},'direction/reaches/3/surface/travel','cast.direction.reaches[3].surface.travel'),
        ('fields',{'surface':{'snap':True}},'direction/reaches/3/surface/snap','cast.direction.reaches[3].surface.snap'),
        ('target',{'target':{'actor':'other','point':'eyes'}},'surface body','requires a rigid body')
    ]:
        invalid=copy.deepcopy(source)
        invalid['cast']['direction']['reaches'][3].update(patch)
        bad=write('invalid-'+label,invalid)
        run('node','authoring/build.mjs','--verify',bad,reject=ts)
        run(studio,'--headless','--program',bad,'--frames','1',reject=cpp)
    print('Both readers rejected all malformed fits')

    # A marker on the rail is visible while its parent may be hidden. Make
    # the marker too tall so signed and open-surface audits must disagree.
    for hidden in [False,True]:
        modified=copy.deepcopy(source)
        instances=modified['world']['instances']
        instances[0]['visible']=not hidden
        trim=dict(name='brass',center=[0,.012,0],paint=instances[0]['paint'],
                  geometry=dict(kind='box',size=[.57,.026,.102]),parent=dict(id=1,body='bar'))
        instances.extend([trim,dict(trim,name='culled',visible=False),dict(trim,name='water',when='fluid')])
        dst=root/('hidden.csv' if hidden else 'shown.csv')
        script=write(dst.stem,modified)
        run('node','authoring/build.mjs','--verify',script)
        aa,bb,ss=capture('test-'+dst.stem,script,23,'--stage-audit',dst)
        assert aa==primary[0][:len(aa)] and bb==primary[1][:len(bb)] and ss==primary[2][:len(ss)]
        audit=rows(dst)
        assert {r['group'] for r in audit}==({'parts','static'} if hidden else {'body','parts','static'})
        assert len(audit)==23*8*(2 if hidden else 3)
        touches=set()
        for r in audit:
            if r['group']=='static':
                assert r['body']=='-2' and r['instance_name'] in ('ball','pad')
            elif r['group']=='parts':
                assert r['instance_name']=='brass' and r['instance']=='4' and int(r['triangle_b'])<12
                if int(r['crossings'])>0:
                    assert r['name']=='$lead' and float(r['gap_mm'])==0
                    touches.add((r['frame'],r['hand'],r['section']))
            else:
                assert r['instance_name']=='bar' and r['instance']==r['body']=='1'
                if r['name']=='$lead' and r['section']=='hand':
                    assert not int(r['crossings']) and abs(float(r['gap_mm'])-.35)<.05
        print('Hidden carrier' if hidden else 'Visible carrier',len(touches),'intersections with trim')
        assert {(str(i),h,s) for i in range(23) for h,s in
                [('left','hand'),('right','hand'),('right','forearm')]}==touches

    small=root/'small.ir.json'
    run('node','authoring/build.mjs','tests/authoring/small-contact.ts','--out',small)
    log=run(studio,'--headless','--validate','--prewarm','--program',small,'--size','320x180',
            '--frames','481','--fps','120','--actors',root/'small.csv','--solid-audit',root/'small-solids.csv')
    assert 'Vulkan errors=0 warnings=0' in log,log
    for side,body in [('right','a'),('left','b')]:
        shift=[v(a,side+'_surface_') for a in rows(root/'small.csv')]
        worst=max(math.dist(a,b) for a,b in zip(shift,shift[1:]))
        gaps=[float(r['gap_mm']) for r in rows(root/'small-solids.csv')
              if r['hand']==side and r['body_name']==body and r['section']=='hand']
        print('44 mm sphere',side,'peak shift step [mm]',1000*worst)
        assert len(shift)==len(gaps)==481 and min(gaps)>.32 and max(gaps)<.38 and worst<.0003


if __name__=='__main__':
    cli=argparse.ArgumentParser()
    cli.add_argument('--studio',type=Path,default=WORK/'build/studio/bin/studio.exe')
    cli.add_argument('--out',type=Path)
    args=cli.parse_args()
    if args.out:
        args.out.mkdir(exist_ok=False,parents=True)
        check(args.out.resolve(),args.studio.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='skin-') as tmp:
            check(Path(tmp),args.studio.resolve())
