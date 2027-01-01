"""Exercise actual wraps, including tick zero and a non-integral display period."""
import argparse
import json
import sys
import tempfile
from pathlib import Path

from body_targets import ROOT,WORK,rows,run

sys.path.insert(0,str(ROOT/'tools'))
from bench import stats


def check(root,studio,flags):
    def take(tag,source,fps,n,extra=()):
        file=ROOT/source
        script=json.loads(file.read_bytes())
        duration=script['duration']
        path=root/(tag+'.csv')
        actors=root/(tag+'-actors.csv')
        events=root/(tag+'-events.jsonl')
        output=run(studio,'--headless','--validate','--prewarm','--prewarm-frames','--loop',
                   '--no-capture','--size','320x180','--shadow','512','--fps',str(fps),'--rate','120',
                   '--frames',str(n),'--metrics',path,'--events',events,'--actors',actors,
                   '--program',file,*flags,*extra)
        (root/(tag+'.log')).write_text(output,encoding='utf8')
        assert 'Vulkan errors=0 warnings=0' in output and 'errors=0 warnings=0 sdk_' in output,output[-1300:]
        result,states=stats(path,0,fps,120,duration)
        cuts=result['loop']['allCuts']
        print(tag,'loop frames',cuts,'reset ms',result['loop']['resetMs'],flush=True)
        assert len(cuts)>=2 and result['loop']['resetMs'] is not None
        assert result['loop']['next32']['worst']>=result['loop']['next16']['worst']
        metrics=rows(path)
        assert all(float(metrics[i]['loop_reset_ms'])>0 for i in cuts)
        for i in cuts:
            assert int(metrics[i]['sim_steps'])==int(metrics[i]['tick'])
        track=rows(actors)
        assert len(track)==n  # these pieces have exactly one actor
        for record,metric in zip(track,metrics):
            assert int(record['epoch'])==int(metric['version'])>>40
            assert record['tick']==metric['tick']
        if abs(fps*duration-round(fps*duration))<1.e-8:
            step=round(fps*duration)
            assert [step,2*step]==cuts[:2]
            for i in range(step,n):
                assert states[i]==states[i%step],(tag,i,states[i],states[i%step])
                for key,value in track[i].items():
                    if key not in ('frame','epoch'):
                        assert value==track[i%step][key],(tag,i,key,value,track[i%step][key])
            signals=[json.loads(line) for line in events.read_text().splitlines()]
            def cycle(epoch):
                return [{k:v for k,v in e.items() if k not in ('epoch','frame')} for e in signals if e['epoch']==epoch]
            assert cycle(1)==cycle(2)
        else:
            assert any(float(metrics[i]['time_s'])>1.e-6 for i in cuts)
    take('moving-body','creation/tidelight.ir.json',30,509)
    take('grab','creation/relay.ir.json',30,288,('--profile',))
    take('fractional','creation/relay.ir.json',23.976,236)


if __name__=='__main__':
    p=argparse.ArgumentParser()
    p.add_argument('--studio',type=Path,default=WORK/'build/studio/bin/studio.exe')
    p.add_argument('--out',type=Path)
    p.add_argument('--prepare-loop',action='store_true')
    p.add_argument('--cpu',action='store_true')
    args=p.parse_args()
    flags=(['--prepare-loop'] if args.prepare_loop else [])+(['--cpu'] if args.cpu else [])
    if args.out:
        args.out.mkdir(exist_ok=False,parents=True)
        check(args.out.resolve(),args.studio.resolve(),flags)
    else:
        with tempfile.TemporaryDirectory(prefix='loops-') as d:
            check(Path(d),args.studio.resolve(),flags)
