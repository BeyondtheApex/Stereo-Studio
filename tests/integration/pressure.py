"""Exercise opt-in finger compression in the public TypeScript and Vulkan player."""
import argparse
import copy
import csv
import json
import math
import os
import statistics
import subprocess
import tempfile
from collections import defaultdict
from pathlib import Path

ROOT=Path(__file__).resolve().parents[2]
WORK=Path(os.environ.get('FRAME_WORK',ROOT.parent/'engine-work'))

def execute(*args,reject=''):
    proc=subprocess.run(args,cwd=ROOT,capture_output=True,encoding='utf8',errors='replace',timeout=240)
    log=proc.stdout+proc.stderr
    if reject:
        assert proc.returncode!=0 and reject in log,(reject,log)
    else:
        assert proc.returncode==0,log
    return log

def rows(p):
    with p.open(encoding='utf-8-sig') as f:return list(csv.DictReader(f))

def check(root,player):
    program=root/'study.ir.json'
    execute('node','authoring/build.mjs','creation/under-pressure.ts','--out',program)
    film=json.loads(program.read_bytes())
    def save(name,data):
        p=root/(name+'.ir.json')
        p.write_text(json.dumps(data),encoding='utf8')
        return p
    def path(name,ext):
        return root/(name+ext)
    def play(name,data,n=112,images=True):
        ir=save(name,data)
        cmd=[player,'--headless','--validate','--size','640x360','--fps','30','--frames',str(n),'--program',ir,
             '--metrics',path(name,'.csv'),'--events',path(name,'-events.jsonl'),'--views',path(name,'-views.csv'),
             '--actors',path(name,'-actors.csv'),'--mesh-audit',path(name,'-mesh.csv'),
             '--finger-audit',path(name,'-fingers.csv'),'--input-log',path(name,'-input.jsonl')]
        if images:cmd.extend(['--sequence',root/name])
        log=execute(*cmd)
        path(name,'.log').write_text(log,encoding='utf8')
        assert 'Vulkan errors=0 warnings=0' in log and 'grabs=1' in log,log
        if images:assert len(list((root/name).glob('*.png')))==2*n
        body=rows(path(name,'.csv'))
        assert len(body)==n
        digits=defaultdict(list)
        for r in rows(path(name,'-fingers.csv')):
            inside,near,wide=[float(r[k]) for k in ('inside_mm2','within_025_mm2','within_1_mm2')]
            assert 0<=inside<1e-7 and 0<=near<=wide+1e-7 and math.isfinite(wide)
            assert float(r['gap_mm'])>=-1e-5 and not int(r['crossings'])
            if r['name']=='$lead' and r['hand']=='right':
                digits[int(r['frame'])].append(r)
            else:assert r['pressure_path']=='idle'
        assert len(digits)==n and all(len(parts)==6 for parts in digits.values())
        for r in rows(path(name,'-mesh.csv')):
            if r['name']=='$lead' and r['hand']=='right' and r['section']=='prop':
                gap=min(float(part['gap_mm']) for part in digits[int(r['frame'])])
                assert abs(gap-float(r['gap_mm']))<1e-5
        return body,digits
    def area(digits):
        samples=[sum(float(r['within_025_mm2']) for r in parts)
                 for parts in digits.values() if parts[0]['grabbed']=='1']
        return statistics.median(samples)
    zero=copy.deepcopy(film)
    zero['world']['physics']['hand']['pressure']['strength']=0
    plain=copy.deepcopy(zero)
    del plain['world']['physics']['hand']['pressure']
    plain['tracks']=[t for t in plain['tracks'] if t['target']!='contact.pressure']
    normal,baseline=play('plain',plain)
    disabled,idle=play('disabled',zero)
    active,skin=play('active',film)
    assert baseline==idle
    for suffix in ['-actors.csv','-events.jsonl','-views.csv','-input.jsonl']:
        reference=path('plain',suffix).read_bytes()
        assert reference==path('active',suffix).read_bytes()==path('disabled',suffix).read_bytes(),suffix
    count=0
    changed=[0,0]
    for i,(a,b,c) in enumerate(zip(normal,disabled,active)):
        for key in ('tick','time_s','grabbed','owner','prop_x','prop_y','prop_z','hand_x','hand_y','hand_z'):
            assert a[key]==b[key]==c[key]
        packet=skin[i][0]
        live=float(packet['pressure_strength'])>0
        assert live==(packet['pressure_path']!='idle')
        assert a['render_upload_bytes']==b['render_upload_bytes']
        assert int(c['render_upload_bytes'])-int(a['render_upload_bytes'])==48*live
        if live:
            count+=1
            assert packet['grabbed']=='1' and packet['pressure_path']=='sparse'
        for eye,post in enumerate(('.png','-right.png')):
            filename=f'f{i:06}{post}'
            ref=(root/'plain'/filename).read_bytes()
            assert ref==(root/'disabled'/filename).read_bytes()
            revised=(root/'active'/filename).read_bytes()
            if count==0:assert revised==ref
            if live and revised!=ref:changed[eye]+=1
    assert count>50 and min(changed)>count*.75
    assert area(skin)>2*area(baseline)>0
    print('Grasp-only uploads',count,'changed per eye',changed,'median area [mm2]',area(baseline),area(skin))
    # Vary the strength independently of the grip and demand the full CPU
    # safety check by exceeding the calibrated preload.
    heavy=copy.deepcopy(film)
    heavy['world']['physics']['hand']['pressure']['preload']=.0022
    channel=next(k for k in heavy['tracks'] if k['target']=='contact.pressure')
    channel['keys']=[{'t':t,'value':x,'ease':'step'} for t,x in [(0,1),(1.25,0),(1.75,.5)]]
    _,guard=play('guard',heavy,n=70,images=False)
    assert guard[36][0]['pressure_path']=='full'
    assert guard[43][0]['pressure_path']=='idle' and guard[43][0]['grabbed']=='1'
    assert guard[58][0]['pressure_path']=='full'
    assert 0<float(guard[58][0]['pressure_strength'])<=.5
    print('Hold, attenuation and full-resolution fallback verified')
    for name,update,native,author in [
        ('preload',lambda w:w['hand']['pressure'].update(preload=.0023),'world.physics.hand.pressure.preload','world/physics/hand/pressure/preload'),
        ('strength',lambda w:w['hand']['pressure'].update(strength=-.3),'world.physics.hand.pressure.strength','world/physics/hand/pressure/strength'),
        ('tiny',lambda w:w['prop'].update(radius=.014),'15 mm','15 mm'),
        ('field',lambda w:w['hand']['pressure'].update(depth=.001),'world.physics.hand.pressure.depth','world/physics/hand/pressure/depth'),
        ('track',lambda w:w['hand'].pop('pressure'),'requires a pressure-enabled','requires a pressure-enabled')
    ]:
        broken=copy.deepcopy(film)
        update(broken['world']['physics'])
        p=save('invalid-'+name,broken)
        execute('node','authoring/build.mjs','--verify',p,reject=author)
        execute(player,'--headless','--program',p,'--frames','1',reject=native)
    print('Five pressure configuration errors rejected at both boundaries')

if __name__=='__main__':
    cli=argparse.ArgumentParser()
    cli.add_argument('--out',type=Path)
    cli.add_argument('--studio',type=Path,default=WORK/'build/studio/bin/studio.exe')
    args=cli.parse_args()
    if args.out:
        args.out.mkdir(parents=True,exist_ok=False)
        check(args.out.resolve(),args.studio.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='pressure-') as p:check(Path(p),args.studio.resolve())
