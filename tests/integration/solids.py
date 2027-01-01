"""Exercise the authored take and its known penetrating motion on the actual player."""
import argparse
import math
import tempfile
from pathlib import Path

from body_targets import WORK, rows, run, v

def angle(r,s,key):
    d=math.dist(v(r,key+'_'),v(s,key+'_'))
    return math.degrees(2*math.asin(min(1,d/2)))

def check(out,studio):
    def render(label,source,fps):
        def dst(ext):return out/(label+ext)
        run('node','authoring/build.mjs',source,'--out',dst('.ir.json'))
        frames=round(6.4*fps)
        log=run(studio,'--program',dst('.ir.json'),'--headless','--validate','--prewarm','--size','448x252',
                '--fps',str(fps),'--frames',str(frames),'--rate','120','--workers','4',
                '--actors',dst('-actors.csv'),'--solid-audit',dst('-solids.csv'),
                '--bodies',dst('-bodies.csv'),'--metrics',dst('.csv'))
        dst('.log').write_text(log,encoding='utf8')
        assert 'Vulkan errors=0 warnings=0' in log and 'grabs=1 releases=1' in log and 'missing=0' in log,log
        actors=rows(dst('-actors.csv'))
        props={int(r['frame']):v(r) for r in rows(dst('-bodies.csv')) if r['body']=='0'}
        solids=rows(dst('-solids.csv'))
        assert len(actors)==len(props)==frames and len(solids)==frames*20
        visited=set()
        for r in solids:
            f=int(r['frame'])
            name=r['body_name']
            key=f,r['hand'],r['section'],name
            assert key not in visited and r['tick']==actors[f]['tick'] and r['name']=='$lead'
            visited.add(key)
            assert name in {'$table','$prop','housing','core','needle'}
            assert r['hand'] in {'left','right'} and r['section'] in {'hand','forearm'}
            gap=float(r['gap_mm'])
            a,b=v(r,'a_'),v(r,'b_')
            assert abs(math.dist(a,b)*1000-abs(gap))<.00003,r
            assert int(r['intersections'])>=int(r['crossings'])>=0
            if abs(gap)>1e-5:assert (gap<0)==(int(r['crossings'])>0),r
            if name=='$prop':
                assert r['shape']=='sphere'
                assert abs(math.dist(props[f],b)-.065)<2.e-7
                assert abs((math.dist(props[f],a)-.065)*1000-gap)<.0003
            else:assert r['shape']=='box'
            if name=='$table':
                distances=[abs(x-y)-h for x,y,h in zip(b,(0,.955,.545),(.68,.035,.32))]
                assert abs(max(distances))<1.e-7,r
        def peak(key,start=0):
            return max((angle(actors[i-1],actors[i],key),i) for i in range(max(1,round(fps*start)),frames))
        wrist=peak('left_normal')
        gaze=peak('gaze')
        print(label,'max step in degrees',wrist,gaze,'worst gap mm',min(float(r['gap_mm']) for r in solids))
        assert wrist[0]<(19 if fps==30 else 8) and gaze[0]<(13 if fps==30 else 4)
        return actors,solids
    original,penetrating=render('regression','tests/authoring/arm-limits.ts',30)
    assert angle(original[168],original[169],'left_normal')<12
    assert angle(original[172],original[173],'gaze')<1
    seam=[r for r in penetrating if r['body_name']=='$table' and r['hand']=='left' and r['section']=='hand']
    assert float(seam[75]['gap_mm'])< -20 and int(seam[75]['crossings'])>0
    assert all(float(r['gap_mm'])>0 for r in (seam[70],seam[81]))
    film,positive=render('film','creation/orrery.ts',120)
    assert all(int(r['crossings'])==0 and float(r['gap_mm'])>=0 for r in positive),min(positive,key=lambda r:float(r['gap_mm']))
    touch=[r for r in positive if r['body_name']=='$prop' and r['section']=='hand' and r['hand']=='right']
    assert sum(float(r['gap_mm'])<.5 for r in touch)>200
    print('Checked',len(positive),'surface/solid pairs and',len(film),'animation samples')

if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('--out',type=Path)
    parser.add_argument('--studio',type=Path,default=WORK/'build/studio/bin/studio.exe')
    args=parser.parse_args()
    if args.out:
        args.out.mkdir(parents=True,exist_ok=False)
        check(args.out.resolve(),args.studio.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='solid-audit-') as tmp:
            check(Path(tmp),args.studio.resolve())
