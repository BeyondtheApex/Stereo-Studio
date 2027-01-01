"""Controlled release workload comparison. No network, background task or display required."""
import argparse
import csv
from contextlib import nullcontext
import hashlib
import json
import math
import os
import re
import statistics
import subprocess
import sys
from collections import Counter
from pathlib import Path

root=Path(__file__).resolve().parents[1]
work=Path(os.environ.get('FRAME_WORK',root.parent/'engine-work'))
fields=('frame_ms','physics_ms','gpu_ms','wait_ms','animation_ms','prepare_ms','forkjoin_ms','pose_stage_ms',
        'skin_ms','user_compute_ms','shadow_ms','surface_ms','filter_ms','style_ms','submit_ms','px_to_graphics_ms',
        'px_to_surface_ms','px_simulate_ms','px_wait_ms','px_summary_gpu_ms','px_snapshot_gpu_ms','px_joint_request_ms','px_load_request_ms',
        'px_sdk_gpu_ms','px_sdk_wait_ms')
states=('tick','time_s','grip','grabbed','body_id','owner','hand_table','sim_steps',
        'left_owner','left_grip','hand_x','hand_y','hand_z','palm_x','palm_y','palm_z',
        'left_palm_x','left_palm_y','left_palm_z','prop_x','prop_y','prop_z')
def require(expr,message):
    if not expr:raise ValueError(message)
def distribution(x):
    x.sort()
    p=lambda q:x[math.ceil(q*len(x))-1]
    return dict(p50=p(.5),p95=p(.95),p99=p(.99),worst=x[-1],mean=statistics.fmean(x))
def playback_time(i,fps,duration):
    t=i/fps
    if duration is None:return 1,t
    periods=math.floor((t+1e-9)/duration)
    # Very short pieces can skip several periods in a single display sample.
    return 1+min(i,periods),max(0.,t-periods*duration)


def check_presentation(i,r,rate):
    """Accept raw views or one fixed tick of explicitly bounded GPU interpolation."""
    if 'sim_display_high' not in r:
        return
    high,low,tick,match=(int(r['sim_display_'+k]) for k in ('high','low','tick','match'))
    fraction=float(r['sim_display_fraction'])
    age=float(r['sim_display_age_ms'])
    gpu=float(r['sim_blend_gpu_ms'])
    volume=int(r['sim_blend_output_bytes'])
    require(high==int(r['sim_sequence']) and 0<=match<=7,f'Stale display endpoint at {i}')
    if match==1:  # PhysicsMatch::Between
        require(low>0 and high==low+1 and tick+1==int(r['sim_tick']),f'Missing display history at {i}')
        require(0<=fraction<1 and abs(fraction-float(r['sim_age_ms'])*rate/1000)<.0001 and
                abs(age-1000/rate)<.0001,f'Wrong interpolation clock at {i}')
        require(r['owner']==r['left_owner']=='1' and r['grabbed']==r['hand_table']=='0',
                f'Delayed live interaction at {i}')
        require(volume>0 and (0<=gpu<=float(r['skin_ms'])+.0001 if float(r['gpu_ms'])>=0 else gpu==-1),
                f'Invalid interpolation work at {i}')
    else:
        require(not low and tick==int(r['sim_tick']) and fraction==1 and
                abs(age-max(0.,float(r['sim_age_ms'])))<.0001,f'Wrong direct display clock at {i}')
        require(not volume and gpu==0,f'Stale interpolation counters at {i}')


retained_fields=('sim_pinned_bytes','sim_pinned_pose_bytes','sim_pinned_pad_bytes','sim_pinned_fluid_bytes')

def check_retention(i,r):
    # Preserve older raw profiles. New counters form an all-or-nothing group.
    if not any(k in r for k in retained_fields):return
    require(all(k in r for k in retained_fields),f'Incomplete retained byte accounting at {i}')
    require('sim_pinned' in r and 'sim_sequence' in r,f'Missing retention identity at {i}')
    slots=int(r['sim_pinned'])
    total,*channels=(int(r[k]) for k in retained_fields)
    require(slots>=0 and total==sum(channels) and all(v>=0 and v%4==0 for v in channels),
            f'Invalid retained channel sum at {i}')
    if not int(r['sim_sequence']):
        require(not total and not slots,f'Retention without a physical world at {i}')
        return
    # A generation cannot change its shape until all leases have retired.
    require(slots>0 and all(v%slots==0 for v in channels),f'Invalid slot accounting at {i}')
    sampled = int(r.get('sim_display_low',0))!=0
    if 'sim_blend_channels' in r:
        mask=int(r['sim_blend_channels'])
        require(0<=mask<1<<len(channels) and sampled==bool(mask),f'Invalid sampling mask at {i}')
        selected=[v for bit,v in enumerate(channels) if mask & (1<<bit)]
        require(all(selected),f'Sampled a missing channel at {i}')
        require(sum(selected)==slots*int(r['sim_blend_output_bytes']),f'Unexpected sampled payload at {i}')
    elif sampled:
        # Historical versions always produced the complete set.
        require(total==slots*int(r['sim_blend_output_bytes']),f'Unexpected retained payload at {i}')


def check_publication(i,r,prior,rate):
    """Check the producing sample, independent of the renderer's frame index."""
    check_presentation(i,r,rate)
    check_retention(i,r)
    if 'sim_world' in r:
        require((int(r['sim_world'])>0)==bool(int(r['sim_sequence'])),f'Wrong simulation world at {i}')
        reads=int(r['sim_contact_pose_reads'])
        volume=int(r['sim_contact_host_bytes'])
        stride=int(r['sim_pose_stride'])
        require(reads>=0 and stride>0 and volume in (0,stride*reads),f'Invalid contact transform reads at {i}')
        target=int(r['target_pose_reads'])
        require(target>=0 and int(r['target_host_bytes']) in (0,target*stride),f'Invalid direction reads at {i}')
    if not int(r.get('sim_sequence',0)):
        if r.get('px_path') in ('1','4'):
            require(int(r['px_slot'])==i%3,f'Legacy publication slot at {i}')
        return
    seq,gen,tick,slot,capacity,pinned,available=(
        int(r['sim_'+k]) for k in ('sequence','generation','tick','slot','capacity','pinned','available'))
    require(seq>0 and gen>0 and 0<=slot<capacity and 1<=pinned<=capacity and 0<=available<=capacity-pinned,
            f'Bad simulation lease at {i}')
    require(int(r['sim_pressure'])==0 and int(r['sim_rejected'])==0,f'Simulation backpressure or rejection at {i}')
    require(tick==int(r['tick']),f'Stale simulation tick at {i}')
    require(-.0001<=float(r['sim_age_ms'])<=1000/rate+.0001,f'Stale display bracket at {i}')
    if r.get('px_path') in ('1','3','4','6'):
        require((gen,tick,slot)==tuple(int(r['px_'+k]) for k in ('generation','tick','slot')),
                f'Mismatched publication at {i}')
    if int(r['sim_reused']):
        require(int(r['sim_steps'])==0 and not int(r['px_submits']) and not int(r['px_snapshot_bytes']),
                f'Unexpected work on reused publication at {i}')
    if prior and int(prior.get('sim_sequence',0)) and int(prior['version'])>>40==int(r['version'])>>40:
        require(r.get('sim_world')==prior.get('sim_world'),f'World changed within epoch at {i}')
        require(gen==int(prior['sim_generation']) and capacity==int(prior['sim_capacity']),
                f'Changed generation or capacity within an epoch at {i}')
        if tick==int(prior['sim_tick']):
            require(int(r['sim_reused']) and seq==int(prior['sim_sequence']) and slot==int(prior['sim_slot']),
                    f'Repeated tick changed sample at {i}')
        else:
            require(tick>int(prior['sim_tick']) and seq>int(prior['sim_sequence']) and not int(r['sim_reused']),
                    f'Publication did not advance at {i}')


def sampling_policy(ir,fallback=False):
    # Authored bypass overrides the baked CLI default. Reading two raw
    # generations can require two device publications with no display transform.
    ports=(p for s in ir.get('compute',{}).get('steps',[]) for p in s.get('ports',[]))
    def reads_history(port):
        source=port.get('publication',{}).get('source','')
        return source in ('physics.rigid.previousOrCurrent','physics.deformable.previousOrCurrent',
                          'physics.fluid.previousOrCurrent')
    return dict(interpolate=bool(ir['presentation'].get('transform')) if 'presentation' in ir else fallback,
                history=any(map(reads_history,ports)))


def check_gpu_interval(i,r):
    """Check raw ticks independently of both the sum of stages and the CPU clock origin."""
    if 'gpu_ms' not in r:return
    total=float(r['gpu_ms'])
    require(math.isfinite(total) and (total>=0 or total==-1),f'Invalid GPU total at {i}')
    if total<0:
        require(not int(r.get('gpu_timestamp_bits',0)),f'Missing GPU interval at {i}')
        return
    if 'filter_ms' in r:
        parts=[float(r[k]) for k in ('skin_ms','shadow_ms','surface_ms','filter_ms','style_ms','read_ms','display_ms')]
        # The presentation transform is included in skin.
        parts.extend(float(r.get(k,0)) for k in ('user_compute_ms','frozen_copy_ms','frozen_replay_ms'))
        exposure=float(r.get('exposure_gpu_ms',-1))
        if exposure!=-1:parts.append(exposure)
        require(min(parts)>=0 and abs(sum(parts)-total)<.0001,f'Invalid GPU timing partition at {i}')
    if 'gpu_timestamp_bits' not in r:return
    bits,period=int(r['gpu_timestamp_bits']),float(r['gpu_period_ns'])
    require(0<bits<=64 and math.isfinite(period) and period>0,f'Invalid GPU clock at {i}')
    ticks=(int(r['gpu_end_ticks'])-int(r['gpu_start_ticks']))&((1<<bits)-1)
    require(math.isclose(total,ticks*period/1e6,rel_tol=1e-5,abs_tol=.0001),f'GPU tick mismatch at {i}')
    # A corrupted start timestamp can produce a consistent sum in the CSV.
    # Bound the duration by the lifetime of the owning submission, allowing
    # quantization and a small rate difference between CPU and device clocks.
    lifetime=(int(r['retire_ns'])-int(r['frame_start_ns']))/1e6
    require(lifetime>=0 and total<=lifetime*1.01+.1+period/1e6,f'GPU exceeds slot lifetime at {i}')


def stats(csv_path,warmup,fps,rate,duration=None,*,interpolate=False,history=False):
    with csv_path.open(encoding='utf8',newline='') as f:
        rows=list(csv.DictReader(f))
    require(len(rows)>warmup,'No remaining timing samples')
    cuts=[]
    previous=1
    for i,r in enumerate(rows):
        require(None not in r and None not in r.values(),f'Bad metric row at {i}')
        require(int(r['frame'])==i and r['presented']=='1',f'Display order at {i}')
        epoch,t=playback_time(i,fps,duration)
        require(int(r['tick'])==math.floor((t+1e-9)*rate),f'Physics drift at {i}')
        if duration is not None:
            require(int(r['version'])==((epoch<<40)|i),f'Wrong loop epoch at {i}')
            require(math.isclose(float(r['time_s']),t,rel_tol=1e-7,abs_tol=1e-7),f'Transport drift at {i}')
            if previous!=epoch:cuts.append(i)
            elif r.get('loop_reset_ms'):require(float(r['loop_reset_ms'])==0,f'Unexpected loop reset at {i}')
            previous=epoch
        require(int(r['render_readback_bytes'])==0,'Unexpected display image readback')
        check_gpu_interval(i,r)
        require(not int(r['contacts_sampled']) or int(r['valid'])==1,f'Missing contact sample at {i}')
        solves=sum(int(r[c]) for c in ('host_steps','device_steps','unpublished_steps'))
        if solves:
            require(solves==int(r['sim_steps']),'Lost a solve')
            require(int(r.get('px_solves',solves))==solves,'Profile missed a solve')
        check_publication(i,r,rows[i-1] if i else None,rate)
        if int(r['device_steps']):
            require(int(r['device_steps'])<=(2 if interpolate or history else 1) and
                    r['contacts_sampled']=='0' and r['valid']=='-1','Device contact semantics')
            require(not int(r.get('px_contact_bytes',0)),'Unexpected contact readback')
            if 'px_path' in r:
                paths=('4','6') if (interpolate or history) and int(r['host_steps']) else ('4',)
                require(r['px_path'] in paths and r['px_tick']==r['tick'],'Stale device pose')
        if r.get('px_path')=='1':
            require(int(r['px_tick'])==int(r['tick']),f'Stale physics publication at {i}')
            if r['px_to_graphics_ms']:
                require(0<=float(r['px_to_graphics_ms'])<=float(r['px_to_surface_ms']),'Disjoint timestamps')
        elif 'px_path' in r:
            require(not r['px_to_graphics_ms'],'Spurious publication timestamp')
        if 'px_sdk_timed' in r:
            timed=int(r['px_sdk_timed'])
            require(0<=timed<=int(r['px_sdk_waits']),'Inconsistent SDK timing coverage')
    sample=rows[warmup:]
    timings={}
    for k in fields:
        x=[float(r[k]) for r in sample if r.get(k) and float(r[k])>=0]
        if k=='px_sdk_gpu_ms':
            x=[float(r[k]) for r in sample if r.get(k) and int(r['px_sdk_timed'])>0
               and r['px_sdk_timed']==r['px_sdk_waits']]
        if x:timings[k]=distribution(x)
    total=lambda k:sum(int(r.get(k,0)) for r in sample)
    report=dict(count=len(sample),timings=timings,missed=sum(float(r['frame_ms'])>1000/fps for r in sample),
        solves=total('sim_steps'),interactiveSteps=total('host_steps'),deviceSteps=total('device_steps'),
        unpublishedSteps=total('unpublished_steps'),gripFrames=total('grabbed'),upload=total('render_upload_bytes'),
        filterDraws=total('filter_draws'),targetPoses=total('target_pose_reads'),targetBytes=total('target_host_bytes'),
        readback=total('render_readback_bytes'),hostSummary=total('px_host_bytes'),
        jointReports=total('px_joint_reports'),jointBytes=total('px_joint_bytes'),
        deviceSnapshots=total('px_snapshot_bytes'),submits=total('px_submits'),
        sdkSubmissions=total('px_sdk_waits'),sdkTimed=total('px_sdk_timed'),
        stepsPerFrame=dict(Counter(r['sim_steps'] for r in sample)))
    streams=[r for r in sample if int(r.get('sim_sequence',0))]
    if streams:
        report['simulation']=dict(capacity=max(int(r['sim_capacity']) for r in streams),
            maxPinned=max(int(r['sim_pinned']) for r in streams),minFree=min(int(r['sim_available']) for r in streams),
            reused=total('sim_reused'),ageMs=distribution([float(r['sim_age_ms']) for r in streams]))
    if streams and 'sim_display_high' in streams[0]:
        between=[r for r in streams if int(r['sim_display_low'])]
        times=[float(r['sim_blend_gpu_ms']) for r in between if float(r['sim_blend_gpu_ms'])>=0]
        require(interpolate or not between,'Unexpected interpolation in the direct display baseline')
        report['presentation']=dict(pairs=len(between),direct=len(streams)-len(between),
            ageMs=distribution([float(r['sim_display_age_ms']) for r in streams]),
            outputBytes=total('sim_blend_output_bytes'),gpuMs=distribution(times) if times else None)
    # Split CPU bottlenecks by actual work. A frame advancing two physics
    # ticks has a different distribution from one with a single solve.
    report['partitions']={}
    for steps in sorted(report['stepsPerFrame'],key=int):
        subset=[r for r in sample if r['sim_steps']==steps]
        report['partitions'][steps]=dict(count=len(subset),
            missed=sum(float(r['frame_ms'])>1000/fps for r in subset),
            timings={name:distribution([float(r[name]) for r in subset])
                     for name in ('frame_ms','physics_ms','gpu_ms','wait_ms')})
    if duration is not None:
        indices=[i for i in cuts if i>=warmup]
        exclude=set(cuts)
        regular=[float(r['frame_ms']) for i,r in enumerate(rows) if i>=warmup and i not in exclude]
        reset=[float(rows[i]['loop_reset_ms']) for i in indices if rows[i].get('loop_reset_ms')]
        def following(window):
            frames={j for i in indices for j in range(i+1,min(i+1+window,len(rows)))}-exclude
            return distribution([float(rows[j]['frame_ms']) for j in frames]) if frames else None
        report['loop']=dict(duration=duration,allCuts=cuts,measuredCuts=indices,
                            next16=following(16),next32=following(32),
                            missedBetweenCuts=sum(t>1000/fps for t in regular),
                            betweenCuts=distribution(regular) if regular else None,
                            cutFrames=distribution([float(rows[i]['frame_ms']) for i in indices]) if indices else None,
                            resetMs=distribution(reset) if reset else None)
    report['firstFrameMs']=float(rows[0]['frame_ms'])
    snapshot=[tuple(r[k] for k in states) for r in rows]
    return report,snapshot

def paired(runs):
    """Keep each pair intact when system load moves between repetitions."""
    bylabel={}
    for r in runs:bylabel.setdefault(r['label'],{})[r['run']]=r
    if len(bylabel)!=2:return {}
    a,b=bylabel
    left,right=bylabel.values()
    require(left.keys()==right.keys(),'Unpaired run')
    def deltas(fetch):
        values=[fetch(right[i])-fetch(left[i]) for i in left]
        return dict(median=statistics.median(values),lower=sum(x<0 for x in values),
                    higher=sum(x>0 for x in values),byRun=values)
    def fields(fetch):
        common=set.intersection(*(set(fetch(r)) for r in runs))
        return {key:{q:deltas(lambda r:fetch(r)[key][q]) for q in ('p50','p95','p99')}
                for key in sorted(common)}
    steps=set.intersection(*(set(r['partitions']) for r in runs))
    return dict(reference=a,comparison=b,firstFrameMs=deltas(lambda r:r['firstFrameMs']),
                missed=deltas(lambda r:r['missed']),all=fields(lambda r:r['timings']),
                bySteps={k:fields(lambda r:r['partitions'][k]['timings']) for k in sorted(steps,key=int)})

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--studio',type=Path,default=work/'build/studio/bin/studio.exe')
    p.add_argument('--candidate',type=Path,help='Secondary studio.exe for --pair binaries')
    p.add_argument('--candidate-program',type=Path,help='Second scene with the same performance for --pair programs')
    p.add_argument('--program',type=Path,default=root/'authoring/studio.ir.json')
    p.add_argument('--out',type=Path,required=True)
    p.add_argument('--pair',choices=['scheduling','simulation','profiling','coverage','publication','startup','binaries','programs','graphics','sensors','rewind','single'],default='scheduling')
    p.add_argument('--frames',type=int,default=730)
    p.add_argument('--warmup',type=int,default=90)
    p.add_argument('--repeat',type=int,default=3)
    p.add_argument('--fps',type=float,default=90)
    p.add_argument('--rate',type=int,default=120)
    p.add_argument('--size',default='1920x1080')
    p.add_argument('--interpolate-physics',action='store_true',help='Use identical delayed presentation on both sides')
    p.add_argument('--cpu',action='store_true',help='Use PhysX CPU on both sides of the comparison')
    p.add_argument('--pad',action='store_true')
    p.add_argument('--fluid',action='store_true')
    p.add_argument('--prewarm',action='store_true')
    p.add_argument('--prewarm-frames',action='store_true')
    p.add_argument('--profile',action='store_true')
    p.add_argument('--prepare-loop',action='store_true',help='Stage a second physics scene before a loop cut')
    p.add_argument('--loop',action='store_true',help='Verify each wrap and report reset frames separately and in full metrics')
    p.add_argument('--sampler',type=Path,help='Optional path to amd-sample.exe, configured in tools/telemetry')
    p.add_argument('--interval-ms',type=int,default=50,help='ADLX poll interval (10–2000 ms)')
    p.add_argument('--sensor-gpu',help='Exact device name from amd-sample.exe --list, if multiple')
    p.add_argument('--limit-ms',type=float,help='Fail if the median P95 of a configuration exceeds this value')
    a=p.parse_args()
    require((a.pair=='binaries')==(a.candidate is not None),'--pair binaries requires a --candidate executable')
    require((a.pair=='programs')==(a.candidate_program is not None),'--pair programs requires --candidate-program')
    require(not (a.prepare_loop and a.pair=='rewind'),'--pair rewind varies --prepare-loop')
    if a.pair=='rewind' or a.prepare_loop:a.loop=True
    if a.sampler:
        require(a.sampler.is_file() and 10<=a.interval_ms<=2000,'Invalid sampler or interval')
        from telemetry import monitor
    else:
        require(a.pair!='sensors' and not a.sensor_gpu,'--pair sensors and --sensor-gpu require --sampler')
    require(a.repeat>=1 and 0<=a.warmup<a.frames,'Invalid sample count')
    require(not (a.profile and a.pair=='profiling'),'Do not enable profile on both sides')
    require(not a.cpu or (not a.pad and not a.fluid and a.pair!='publication'),
            '--cpu cannot exercise the Direct GPU publication, FEM or fluid backends')
    require(a.pair!='graphics' or a.warmup==0 and not a.prewarm_frames,
            'Use --warmup 0 and omit --prewarm-frames when comparing graphics startup')
    require(a.pair!='startup' or not a.prewarm and a.warmup==0,
            'Measure startup with --warmup 0 and without --prewarm')
    a.out=a.out.resolve()
    a.out.mkdir(parents=True,exist_ok=False)
    common=[str(a.studio.resolve()),'--program',str(a.program.resolve()),'--headless','--size',a.size,
            '--fps',str(a.fps),'--rate',str(a.rate),'--frames',str(a.frames),'--warmup',str(a.warmup)]
    if a.prewarm_frames:common.append('--prewarm-frames')
    if a.interpolate_physics:common.append('--interpolate-physics')
    if a.prepare_loop:common.append('--prepare-loop')
    for flag in ('cpu','pad','fluid','prewarm','profile','loop'):
        if getattr(a,flag):common.append('--'+flag)
    variations={
        'scheduling':{'serial':['--workers','0'],'concurrent':['--workers','4','--parallel-frame']},
        'simulation':{'inline':['--workers','4'],'overlap':['--workers','4','--pipeline-simulation']},
        'profiling':{'normal':[],'profile':['--profile']},
        'coverage':{'single':['--samples','1'],'msaa4':['--samples','4']},
        'publication':{'host':['--host-state'],'auto':[]},
        'binaries':{'baseline':[],'candidate':[]},
        'programs':{'baseline':[],'candidate':[]},
        'startup':{'cold':[],'prewarmed':['--prewarm']},
        'graphics':{'lazy':[],'prepared':['--prewarm-frames']},
        'sensors':{'normal':[],'observed':[]},
        'rewind':{'reset':[],'staged':['--prepare-loop']},
        'single':{'standard':[]}
    }[a.pair]
    reference=None
    allruns=[]
    for i in range(a.repeat):
        order=list(variations)
        if i%2:order.reverse()
        for key in order:
            name=f'{i:02}-{key}'
            file=a.out/(name+'.csv')
            cmd=common+variations[key]+['--metrics',str(file)]
            if key=='candidate':
                if a.pair=='binaries':cmd[0]=str(a.candidate.resolve())
                else:cmd[cmd.index('--program')+1]=str(a.candidate_program.resolve())
            observed=bool(a.sampler) and (a.pair!='sensors' or key=='observed')
            clock=a.out/(name+'-sensor.csv')
            scope=monitor.monitor(a.sampler.resolve(),clock,a.interval_ms,a.sensor_gpu) if observed else nullcontext()
            with scope:
                result=subprocess.run(cmd,cwd=root,capture_output=True,encoding='utf8',errors='replace',timeout=600)
            output=result.stdout+result.stderr
            (a.out/(name+'.log')).write_text(output,encoding='utf8')
            require(result.returncode==0 and 'Vulkan errors=0 warnings=0' in output,name+' runtime failed')
            duration=None
            ir=json.loads(Path(cmd[cmd.index('--program')+1]).read_bytes())
            if a.loop:
                time_map=ir.get('sequence',{}).get('time')
                duration=float(time_map[-1]['at'] if time_map else ir['duration'])
            data,state=stats(file,a.warmup,a.fps,a.rate,duration,**sampling_policy(ir,a.interpolate_physics))
            require(len(state)==a.frames,name+' dropped display sample')
            if a.pair=='rewind':require(data['loop']['measuredCuts'],'No measured loop cut, increase --frames')
            if reference is None:reference=state
            mismatch=sum(old!=new for old,new in zip(reference,state))
            # Scheduling/profiling should not affect a same-device deterministic replay.
            # For imported programs, compare events exactly and expose small float variation separately.
            require(all(old[:10]==new[:10] for old,new in zip(reference,state)),name+' changed event or ownership')
            binary=Path(cmd[0])
            data['artifacts']={f.name:hashlib.sha256(f.read_bytes()).hexdigest() for f in
                               [binary,binary.parent/'studio_physx.dll',*binary.parent.glob('PhysX*.dll')] if f.is_file()}
            scene=Path(cmd[cmd.index('--program')+1])
            data['programSha256']=hashlib.sha256(scene.read_bytes()).hexdigest()
            info=re.search(r'^filters=.*',output,re.MULTILINE)
            if info:data['filters']=dict((k,int(v)) for k,v in re.findall(r'(\w+)=(\d+)',info[0]))
            load=re.search(r'^program=.* load_ms=([.0-9]+)',output,re.MULTILINE)
            if load:data['loadMs']=float(load[1])
            prepared=re.search(r'^warmup_render_slots=(\d+) frame_buffers_ms=([.0-9]+)',output,re.MULTILINE)
            if prepared:data.update(preparedSlots=int(prepared[1]),prepareFramesMs=float(prepared[2]))
            warm=re.search(r'^warmup_physics_steps=([0-9]+) load_ms=([.0-9]+)',output,re.MULTILINE)
            if warm:data.update(prewarmSteps=int(warm[1]),prewarmMs=float(warm[2]))
            data.update(label=key,run=i,command=cmd,poseDifferences=mismatch,
                        device=re.search('^device=.*',output,re.MULTILINE).group(),
                        memory=re.findall('^vma .*',output,re.MULTILINE),
                        physicsMemory=re.findall('^physics_memory .*',output,re.MULTILINE))
            if observed:
                device=data['device'].split(' driver=',1)[0]
                data['sensors']=monitor.summary(file,clock,a.warmup,device)
                data['sampler']={'file':a.sampler.name,'intervalMs':a.interval_ms,
                                 'sha256':hashlib.sha256(a.sampler.read_bytes()).hexdigest()}
            allruns.append(data)
            print(name,data['timings']['frame_ms'],'missed',data['missed'],'pose differences',mismatch,flush=True)
    p95={k:statistics.median(r['timings']['frame_ms']['p95'] for r in allruns if r['label']==k) for k in variations}
    (a.out/'results.json').write_text(json.dumps(dict(medianP95=p95,paired=paired(allruns),runs=allruns),indent=2),encoding='utf8')
    print('P95 medians',p95)
    if a.limit_ms and max(p95.values())>a.limit_ms:return 2
    return 0
if __name__=='__main__':
    sys.exit(main())
