"""Verify public palm animation, actual skinned surfaces and UTF-8 paths."""
import argparse
import csv
import json
import math
import os
import subprocess
import tempfile
from pathlib import Path

root=Path(__file__).resolve().parents[2]
work=Path(os.environ.get('FRAME_WORK',root.parent/'engine-work'))
parser=argparse.ArgumentParser()
parser.add_argument('--studio',type=Path,default=work/'build/studio/bin/studio.exe')
parser.add_argument('--out',type=Path)
args=parser.parse_args()

def run(*cmd,reject=''):
    r=subprocess.run(cmd,cwd=root,encoding='utf8',errors='replace',capture_output=True,timeout=150)
    text=r.stdout+r.stderr
    if reject:assert r.returncode and reject in text,text
    else:assert not r.returncode,text
    return text

def check(directory):
    stage=directory/'片场 🎥'
    stage.mkdir()
    exe=args.studio.resolve()
    ir=stage/'候车 动作.ir.json'
    run('node','authoring/build.mjs','creation/afterlight.ts','--out',ir)
    def play(path,name,at,n,fps,*extra):
        trace=stage/(name+' 手掌.csv')
        log=run(exe,'--program',path,'--headless','--validate','--limb-audit',trace,
            '--time',str(at),'--size','400x226','--fps',str(fps),'--frames',str(n),*extra)
        assert 'Vulkan errors=0 warnings=0' in log and path.name in log,log
        (stage/(name+'.log')).write_text(log,encoding='utf8')
        with trace.open() as f:return list(csv.DictReader(f))
    exact=stage/'曲面.csv'
    rows=play(ir,'复测',5.15,355,120,'--actors',stage/'角色.csv','--mesh-audit',exact)
    with exact.open() as f:triangles=list(csv.DictReader(f))
    assert len(triangles)==355*5
    own=[r for r in triangles if r['section']=='leg' and r['hand']==r['side']]
    assert len(own)==355*2
    # The sparse vertical raster is a convenient approximate support patch.
    # Test it against the complete rendered hand and leg triangle sections.
    for r in own:
        assert not int(r['crossings']) and not int(r['intersections']),r
        assert float(r['gap_mm'])>0 and r['triangle_a'] and r['triangle_b'],r
        witness=math.dist([float(r['a_'+d]) for d in 'xyz'],[float(r['b_'+d]) for d in 'xyz'])
        assert abs(witness*1000-float(r['gap_mm']))<1e-6,r
        if 5.86<=float(r['time_s'])<=6.9:assert float(r['gap_mm'])<.6,r
    print('Exact skinned surfaces',len(own),'hand/leg pairs, minimum distance',min(float(r['gap_mm']) for r in own))
    assert rows and not any(int(r['over_mm2']) for r in rows)
    assert all(float(r['gap_mm'])>=-.05 for r in rows)
    for hand in ('left','right'):
        subset=[r for r in rows if r['hand']==hand and r['thigh']==hand and 5.86<=float(r['time_s'])<=6.90]
        assert len(subset)>=124
        gap=[float(r['gap_mm']) for r in subset]
        area=min(int(r['near_mm2']) for r in subset)
        assert max(gap)<.6 and area>190,(hand,min(gap),max(gap),area)
        for field,hi in [('palm_mm',1.3),('tips_mm',1.6)]:
            assert all(r[field] and 0<float(r[field])<hi for r in subset),(hand,field)
        print(hand,'gap mm',min(gap),max(gap),'minimum near area',area)
    with (stage/'角色.csv').open() as f:poses=list(csv.DictReader(f))
    for side in ('left','right'):
        for joint in ('palm','wrist','elbow'):
            p=[[float(r[side+'_'+joint+'_'+c]) for c in 'xyz'] for r in poses]
            peak=max(math.dist(a,b) for a,b in zip(p,p[1:]))
            assert peak<.010,(side,joint,peak)
    # Counterexamples should genuinely fail the contact test, including the
    # case of a mispositioned hand that completely misses the clothing.
    for direction in (-1,1):
        spec=json.loads(ir.read_bytes())
        lane=next(t for t in spec['tracks'] if t['target']=='actor.leftHand')
        for k in lane['keys']:k['value'][1]+=.015*direction
        bad=stage/f'测试 {direction}.ir.json'
        bad.write_text(json.dumps(spec),encoding='utf8')
        mesh=stage/f'移动{direction} 曲面.csv'
        rows=play(bad,'移动'+str(direction),6.2,2,120,'--mesh-audit',mesh)
        with mesh.open() as f:
            pair=next(r for r in csv.DictReader(f) if r['section']=='leg' and r['hand']==r['side']=='left')
        if direction<0:assert int(pair['crossings'])>0 and float(pair['gap_mm'])==0,pair
        else:assert not int(pair['intersections']) and float(pair['gap_mm'])>6,pair
        left=next(r for r in rows if r['hand']=='left' and r['thigh']=='left')
        assert float(left['gap_mm'])*direction>9,left
    saved=stage/'保存.ir.json'
    photo=stage/'照片'
    seq=stage/'双眼 序列'
    # A neutral authored arc also exercises both extra native track bindings.
    spec=json.loads(ir.read_bytes())
    spec['tracks']+=[dict(target=f'actor.{side}ElbowArc',keys=[dict(t=0,value=0,ease='smooth')])
                     for side in ('left','right')]
    explicit=stage/'显式弧段.ir.json'
    explicit.write_text(json.dumps(spec),encoding='utf8')
    play(explicit,'保存',6.2,4,30,'--capture',photo,'--photo-hz','30','--shot',stage/'画面.png',
         '--sequence',seq,'--save-program',saved)
    assert len(list(seq.glob('*.png')))==8 and (stage/'画面-right.png').is_file()
    for eye in ('','-right'):
        assert (seq/f'f000003{eye}.png').read_bytes()==(stage/f'画面{eye}.png').read_bytes()
    assert list(photo.glob('*/*/linear.exr')) and list(photo.glob('*/*/right.dng'))
    assert len(json.loads(saved.read_bytes())['tracks'])==len(spec['tracks'])
    play(saved,'读取',6.2,2,120)
    missing=stage/'缺失 ⛔.ir.json'
    run(exe,'--program',missing,'--headless','--frames','1',reject=missing.name)
    print('Checked 355 high-rate poses, two contact counterexamples, Unicode media and explicit arcs.')

if args.out:
    out=args.out.resolve()
    out.mkdir(parents=True,exist_ok=False)
    check(out)
else:
    with tempfile.TemporaryDirectory(prefix='studio-palms-') as tmp:check(Path(tmp))
