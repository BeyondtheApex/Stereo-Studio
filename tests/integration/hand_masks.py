"""Public SDK to multiview pixels. Requires Pillow for reading the two PNGs."""
import argparse
import json
import tempfile
from pathlib import Path

from PIL import Image, ImageChops
from body_targets import WORK, run, rows


def inspect(path, nails):
    with Image.open(path) as im:
        right,left,tip=im.convert('RGB').split()
    def mask(ch):
        return ch.point(lambda x: 255 if x>180 else 0)
    def count(ch):
        return ch.histogram()[255]
    right,left,tip=map(mask,(right,left,tip))
    assert min(count(right),count(left))>240, path
    assert right.getbbox()[0]<left.getbbox()[0], path
    assert count(ImageChops.darker(left,right))==0, path
    assert not count(ImageChops.subtract(tip,ImageChops.lighter(right,left))), path
    fingers=[count(ImageChops.darker(hand,tip)) for hand in (right,left)]
    if nails:
        assert min(fingers)>5,(path,fingers)
    else:
        assert count(tip)==0,(path,fingers)
    return (count(right),count(left),*fingers)


def check(root, studio):
    script=root/'hands.ir.json'
    run('node','authoring/build.mjs','tests/authoring/hand-mask.ts','--out',script)
    spec=json.loads(script.read_bytes())
    assert spec['skeleton']['handDetail']=='closeup'
    def play(name,data,actors=1,meshes=1,render=False,reject=None):
        path=root/(name+'.ir.json')
        path.write_text(json.dumps(data),encoding='utf8')
        if reject:
            run('node','authoring/build.mjs','--verify',path,reject=reject)
        out=root/name
        record=root/(name+'.csv')
        args=['--time','1.84','--sequence',out] if render else []
        log=run(studio,'--program',path,'--headless','--validate','--no-capture',
                '--frames','3','--fps','12','--size','832x468','--shadow','1024',
                '--actors',record,*args,reject=reject)
        if reject:return
        (root/(name+'.log')).write_text(log,encoding='utf8')
        assert 'Vulkan errors=0 warnings=0' in log and f'actors={actors} meshes={meshes} ' in log,log
        track=rows(record)
        assert len(track)==3*actors
        if render:
            frames=sorted(out.glob('*.png'))
            assert len(frames)==6
            assert frames[0].read_bytes()!=frames[1].read_bytes()
            print(name,'right, left, right nails, left nails',
                  [inspect(p,name=='closeup') for p in frames],flush=True)
        return track
    detailed=play('closeup',spec,render=True)
    spec['skeleton']['handDetail']='base'
    original=play('base',spec,render=True)
    assert detailed==original,'adding nail plates changed the directed poses'
    # Same GLB, distinct variant, repeated roles in both groups.
    def role(name,detail):
        skeleton={'asset':spec['skeleton']['asset']}
        if detail:skeleton['handDetail']=detail
        return dict(name=name,duration=spec['duration'],tracks=[],skeleton=skeleton)
    spec['cast']['roles']=[role('detail','closeup'),role('copy','closeup'),role('plain',None)]
    play('mixed',spec,actors=4,meshes=2)
    # Same detail and same asset can have distinct skinning weights.
    variants=spec['cast']['roles']
    variants[0]['skeleton']['stabilizeHandSkin']=True
    play('distinct-skin',spec,actors=4,meshes=3)
    variants[1]['skeleton']['stabilizeHandSkin']=True
    play('shared-skin',spec,actors=4,meshes=2)
    variants[1]['skeleton']['stabilizeHandSkin']='true'
    play('bad-skin',spec,reject='stabilizeHandSkin')
    variants[1]['skeleton']['stabilizeHandSkin']=False
    spec['cast']['roles'][0]['skeleton']['handDetail']='unregistered'
    play('bad-role',spec,reject='handDetail')
    spec['cast']['roles']=[]
    spec['skeleton']['handDetail']=True
    play('bad-lead',spec,reject='handDetail')
    print('Both readers reject invalid detail. Distinct variants and shared meshes passed.')


if __name__=='__main__':
    p=argparse.ArgumentParser()
    p.add_argument('--studio',type=Path,default=WORK/'build/studio/bin/studio.exe')
    p.add_argument('--out',type=Path)
    args=p.parse_args()
    if args.out:
        args.out.mkdir(parents=True,exist_ok=False)
        check(args.out.resolve(),args.studio.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='hand-masks-') as d:
            check(Path(d),args.studio.resolve())
