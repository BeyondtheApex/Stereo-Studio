"""Compare GPU body-relative lamps against independently transformed world lamps."""
import argparse
import copy
import json
import tempfile
from pathlib import Path
import OpenEXR
import numpy as np

from body_targets import WORK, add, rotate, rows, run, v


def check(folder,player):
    ir=folder/'lamps.ir.json'
    run('node','authoring/build.mjs','tests/authoring/lights.ts','--out',ir)
    scene=json.loads(ir.read_bytes())
    scene['output'].update(dng=False,preview=True)
    def write(key,obj):
        dst=folder/(key+'.ir.json')
        dst.write_text(json.dumps(obj),encoding='utf8')
        return dst

    def shot(name,program,t,flags=(),poses=False):
        file=write(name,program)
        metrics=folder/(name+'.csv')
        bodies=folder/(name+'-bodies.csv')
        take=folder/name
        log=run(player,'--headless','--validate','--program',file,'--frames','1',
                '--size','496x280','--time',str(t),'--exact','--capture',take,
                '--photo-hz','30','--fps','30','--profile','--metrics',metrics,*flags,
                *(['--bodies',bodies] if poses else []))
        (folder/(name+'.log')).write_text(log,encoding='utf8')
        assert 'Vulkan errors=0 warnings=0' in log and 'missing=0' in log,log
        file,=take.glob('take-*/**/linear.exr')
        record=OpenEXR.File(str(file),separate_channels=True)
        assert len(record.parts)==2
        data=np.stack([np.stack([p.channels[c].pixels for c in 'RGB'],axis=-1) for p in record.parts]).astype(np.float32)
        assert np.isfinite(data).all()
        return data,rows(metrics)[-1],(rows(bodies)[-1] if poses else None)
    def resolved(record):
        obj=copy.deepcopy(scene)
        fixed=obj['world']['instances'][0]
        for l in obj['world']['lights']['points']:
            if 'body' not in l:continue
            if l.pop('body')=='stand':
                center,q=fixed['center'],fixed['rotation']
            else:
                center,q=v(record),v(record,'q')+[float(record['qw'])]
            l['at']=add(center,rotate(q,l['at']))
        return obj
    for label,t,flags in [('early',.32,[]),('late',1.425,[]),('reference',1.08,['--cpu'])]:
        actual,m,pose=shot(label,scene,t,flags,True)
        assert pose['body']=='3',pose
        world=resolved(pose)
        expected,base,_=shot(label+'-world',world,t,flags)
        err=np.abs(actual-expected)
        print(label,'absolute error P99/max per eye',[(np.quantile(a,.99),a.max()) for a in err])
        for eye in err:
            assert eye.max()<.012 and np.quantile(eye,.999)<.001
        if not flags:
            assert int(m['host_steps'])==int(m['target_pose_reads'])==0,m
            assert int(m['device_steps'])>0
        if label=='early':
            live,_,_=shot('no-readback',scene,t)
            assert np.array_equal(actual,live)
            for k in [1,7]:
                off=copy.deepcopy(scene)
                off['world']['lights']['points'][k]['power']=0
                dark,_,_=shot('off-'+str(k),off,t)
                change=np.abs(actual-dark)
                print(k,'mean contribution',change.mean(axis=(1,2,3)))
                assert np.min(change.mean(axis=(1,2,3)))>.01
        if label=='late':
            # A translated world-space offset must differ from the rotated one.
            twist=copy.deepcopy(world)
            at=scene['world']['lights']['points'][7]['at']
            twist['world']['lights']['points'][7]['at']=add(v(pose),at)
            wrong,_,_=shot('translation-only',twist,t)
            assert np.abs(actual-wrong).mean()>.008
            for i in range(7):
                swap=copy.deepcopy(scene)
                lights=swap['world']['lights']['points']
                if i==1:continue
                lights[i],lights[7]=lights[7],lights[i]
                result,_,_=shot('slot-'+str(i),swap,t)
                assert np.max(np.abs(actual-result))<.005
    # Both packed halves are live. The proxy itself can remain invisible.
    # Start from a solved state with no contact, so its local frame is identity.
    paired=copy.deepcopy(scene)
    paired['world']['physics'].update(hand=dict(at=[-.038,1.24,.26],radius=.033),
        prop=dict(at=[.225,1.24,.26],radius=.036,color=[.122,.34,.296]))
    paired['timeline'][0]['position']=[-.038,1.24,.26]
    lamps=paired['world']['lights']['points']
    lamps[4]=dict(body='$hand',at=[0,.012,.015],power=.064,radius=.059,rgb=[.049,1,.137])
    lamps[5]=dict(body='$prop',at=[.016,.04,.032],power=.078,radius=.062,rgb=[1,.08,.414])
    lamps[6]={**lamps[7],'at':[.061,.042,-.096],'power':.067}
    for backend,flags in [('vulkan',[]),('cpu',['--cpu'])]:
        source='builtins-'+backend
        data,stats,_=shot(source,paired,.075,flags)
        other=copy.deepcopy(paired)
        for j in (4,5):
            light=other['world']['lights']['points'][j]
            prefix=light.pop('body')[1:]+'_'
            light['at']=add(v(stats,prefix),light['at'])
        ref,_,_=shot(source+'-fixed',other,.075,flags)
        diff=np.abs(data-ref)
        print(source,'P99/max',np.quantile(diff,.99),diff.max())
        assert diff.max()<.012 and np.quantile(diff,.999)<.001
    for body in ['$hand','$prop','pin','missing']:
        bad=copy.deepcopy(scene)
        bad['world']['lights']['points'][7]['body']=body
        invalid=write('invalid-'+body,bad)
        run('node','authoring/build.mjs','--verify',invalid,reject='Unknown light body')
        run(player,'--headless','--program',invalid,'--frames','1',reject='Unknown light body')
    print('Invalid light parents rejected by both readers')


if __name__=='__main__':
    p=argparse.ArgumentParser()
    p.add_argument('--out',type=Path)
    p.add_argument('--studio',type=Path,default=WORK/'build/studio/bin/studio.exe')
    args=p.parse_args()
    if args.out:
        args.out.mkdir(parents=True,exist_ok=False)
        check(args.out.resolve(),args.studio.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='body-lamp-') as tmp:
            check(Path(tmp),args.studio.resolve())
