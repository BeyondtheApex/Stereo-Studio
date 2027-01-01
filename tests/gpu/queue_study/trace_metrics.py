"""Private comparison of timestamp envelopes, never shader utilization.

Input is the isolated engine's submission trace, plus the SDK's existing
compute profiling queries. A file may include multiple queue owners and
host completion waits. Only the specifically selected releases can contribute
dependencies to each graphics submission. The overlap measure uses the intersection
of the two unions so nested query ranges are counted only once.
"""
from collections import defaultdict
from pathlib import Path
import csv,json,math,re,statistics as st

import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[3]/"tools"))
from performance.intervals import Calibrated, clip, duration, indexed, intersect, only, overlap, require, unite

def quantile(values,p):
    return sorted(values)[max(0,math.ceil(len(values)*p/100)-1)]

def read_events(text):
    events=defaultdict(list)
    kinds='study clock publish summary step solver selected submit dependency ticks wait sdk observed global'
    handles={'timeline','queue','peer','graphics','prior_timeline','cmd','context'}
    strings=handles|{'sample','source','site','extension'}
    for line in text.splitlines():
        m=re.match(r'^gpu_(\w+) (.+)$',line)
        if not m or m[1] not in kinds.split():continue
        entry={}
        for key,value in re.findall(r'(\w+)=([^\s]+)',m[2]):
            if key in handles:value=value.upper().removeprefix('0X').lstrip('0') or '0'
            elif key not in strings:value=float(value) if key=='period_ns' else int(value)
            entry[key]=value
        events[m[1]].append(entry)
    return events

def write_csv(file,entries):
    if not entries:return
    with file.open('w',newline='',encoding='utf8') as f:
        w=csv.DictWriter(f,fieldnames=list(entries[0]))
        w.writeheader()
        w.writerows(entries)

def validate(events,route,n,rows):
    setup=only(events['study'])
    require(setup['extension'] in ['VK_KHR_calibrated_timestamps','VK_EXT_calibrated_timestamps'],'No common device timestamp domain')
    g=setup['graphics']
    split=route in ('split','compute')
    required=1 if route in ('family','compute') else 2
    p=setup['peer'] if split else g
    require(setup['split']==int(split) and setup['peer']!=g and setup['available']>=required,"Queues not comparable")
    for kind in ['submit','dependency','ticks','wait']:
        require(all(r['queue']==g for r in events[kind]),'Graphics queue mismatch',kind)
    for kind in ['publish','summary','solver','step','sdk']:
        require(all(r['queue']==p for r in events[kind]),'Physics queue mismatch',kind)
    require(all(r['result']==0 for kind in ['submit','wait','global'] for r in events[kind]),"Vulkan failure")
    by_point=indexed(events['submit'],'point')
    renders=[entry for _,entry in sorted(by_point.items()) if entry['source']=='render']
    require(len(renders)==n,'Missing render submissions',len(renders),n)
    selected=indexed(events['selected'],'point')
    releases={(r['timeline'],r['point']):r for r in events['publish']}
    require(len(releases)==len(events['publish']),'Repeated producer signal')
    deps=defaultdict(dict)
    for wait in events['dependency']:
        require(wait['value']>0 and (wait['timeline'],wait['value']) in releases,
                'Unknown or binary release on headless path',wait)
        require(wait['stage']>0 and (wait['stage']&0x10000)==0,'Unexpected all-commands wait',wait)
        group=deps[wait['point']]
        require(wait['timeline'] not in group,'Duplicate semaphore wait',wait)
        group[wait['timeline']]=wait['value']
    # These two physics cases always consume the chosen pose buffer. With
    # interpolation the previous sample is also read by the same dispatch.
    for row,submit in zip(rows,renders,strict=True):
        point=submit['point']
        require(point in selected,'No physical source on render',point)
        source=selected[point]
        require(source['value']>0 and source['version']>0,'Missing device publication',point)
        expected={source['timeline']:source['value']}
        if source['prior_value']:
            key=source['prior_timeline']
            expected[key]=max(expected.get(key,0),source['prior_value'])
            require((key,source['prior_value']) in releases,'Missing previous producer release',point)
            require(source['prior_tick']<=source['tick'],'Invalid interpolation order',source)
        require(expected==deps[point] and len(expected)==submit['waits'],'Unrelated or missing wait',point,expected,deps[point])
        require((source['timeline'],source['value']) in releases,'Missing current release',point)
        require(submit['record_ns']<=submit['submit_ns']<=submit['locked_ns']<=submit['return_ns'],'Host timer order')
        require(int(row['version'])==submit['version'],'Draw version mismatch',point,row['version'],submit['version'])
    require(len(selected)==n,'Missing or unowned physical selections')
    return renders,selected

def summarize(file,route,n,warm,observing=True,*,replay=False):
    text=file.with_suffix('.log').read_text(encoding='utf8')
    with file.with_suffix('.csv').open(newline='',encoding='utf8') as f:
        rows=list(csv.DictReader(f))
    events=read_events(text)
    renders,selections=validate(events,route,n,rows)
    folder=file.parent/(file.name+'-trace')
    if not replay:
        folder.mkdir()
    def emit(name,entries):
        if not replay: write_csv(name,entries)
    for name,entries in events.items():emit(folder/(name+'.csv'),entries)
    report=dict(queue=route,frames=n,warm=warm,counts={name:len(seq) for name,seq in events.items()},
                releases=len(events['publish']),
                empty_markers=sum(r['commands']==0 for r in events['publish']),
                previous=sum(r['prior_value']!=0 for r in events['selected']))
    def finish():
        path=folder/'summary.json'
        if replay:
            require(json.loads(path.read_text(encoding='utf8'))==report,'Trace summary mismatch',path)
        else:
            path.write_text(json.dumps(report,indent=2,allow_nan=False),encoding='utf8')
        return report
    if not observing:return finish()
    clock=Calibrated(events)
    report.update(tick_bits=clock.bits,period_ns=clock.duration_ns,clock_bound_ns=clock.max_skew,
                  host_drift_ns=clock.drift)
    require(only(events['observed'])['passes']==len(events['sdk'])>0,'Incomplete SDK observation')
    require(events['solver'] and events['step'],'No solve statistics')
    ticks=indexed(events['ticks'],'point')
    sdk=[]
    summary=[]
    for name,target in [('sdk',sdk),('summary',summary)]:
        for r in events[name]:
            a,b=clock.interval(r)
            target.append((a,b))
            if name=='summary':
                require(a<=clock.delta(r['summary'])<=b,'Inverted summary split',r)
        if target:
            emit(folder/(name+'-ordered.csv'),
                      [dict(begin_ns=a,end_ns=b,elapsed_ns=b-a) for a,b in sorted(target)])
    report.update(queried_sdk_steps=sum(r['sdk_timed'] for r in events['step']),
                  untimed_steps=sum(r['sdk_timed']==0 for r in events['step']),
                  valid_zero_sdk=sum(a==b for a,b in sdk),valid_zero_summary=sum(a==b for a,b in summary))
    # SDK passes can also occur outside the measured simulation steps, e.g.
    # during prewarm. Never drop these raw records or silently count them as
    # frame work. Only the presentation interval contributes to the ratios.
    waits=defaultdict(int)
    for r in events['wait']:
        waits[r['point']]+=r['end_ns']-r['begin_ns']
    frames=[]
    for i,(row,submit) in enumerate(zip(rows,renders,strict=True)):
        key=submit['point']
        source=selections[key]
        first,last=clock.interval(ticks[key])
        start=submit['record_ns']-clock.host['start']
        issue=submit['submit_ns']-clock.host['start']
        locked=submit['locked_ns']-clock.host['start']
        ret=submit['return_ns']-clock.host['start']
        frames.append(dict(frame=i,point=key,version=submit['version'],publication=source['version'],tick=source['tick'],
                           previous_tick=source['prior_tick'],release=source['value'],prior_release=source['prior_value'],
                           sampled_tick=int(row['tick']),frame_ms=float(row['frame_ms']),wait_ms=float(row['wait_ms']),
                           stage_ms=float(row['submit_ms']),gpu_ms=float(row['gpu_ms']),
                           record_ns=start,issue_ns=issue,locked_ns=locked,return_ns=ret,
                           record_ms=(issue-start)*1e-6,lock_ms=(locked-issue)*1e-6,driver_ms=(ret-locked)*1e-6,
                           host_wait_ms=waits.get(key,0)*1e-6,begin_ns=first,end_ns=last,elapsed_ns=last-first,
                           issue_to_begin_ms=(first-issue)*1e-6,completion_from_record_ms=(last-start)*1e-6))
    kept=frames[warm:]
    require(kept,'No measured frames')
    graphics=unite((f['begin_ns'],f['end_ns']) for f in kept)
    require(graphics,'No nonzero graphics queries')
    lo,hi=graphics[0][0],graphics[-1][1]
    measured_sdk=clip(sdk,lo,hi)
    measured_summary=clip(summary,lo,hi)
    require(measured_sdk,'No SDK pass inside the graphics observation interval')
    combined=unite(measured_sdk+measured_summary)
    overlap_pairs=intersect(graphics,combined)
    emit(folder/'gpu-union.csv',[
        dict(stream=label,begin_ns=a,end_ns=b,elapsed_ns=b-a) for label,group in
        [('graphics',graphics),('sdk',measured_sdk),('summary',measured_summary),('all_physics',combined),
         ('intersection',overlap_pairs)] for a,b in group])
    report.update(gpu_span_ms=(hi-lo)/1e6,queried_sdk_count=sum(b>lo and a<hi for a,b in sdk),
                  queried_summary_count=sum(b>lo and a<hi for a,b in summary),
                  gpu_sdk=overlap(graphics,measured_sdk),gpu_all=overlap(graphics,combined))
    if measured_summary:report['gpu_summary']=overlap(graphics,measured_summary)
    for r in frames:
        a,b=r['begin_ns'],r['end_ns']
        r['physical_overlap_ms']=duration(clip(combined,a,b))*1e-6
        r['sdk_overlap_ms']=duration(clip(measured_sdk,a,b))*1e-6
    emit(folder/'graphics.csv',frames)
    epoch=clock.host['start']
    recordings=unite((r['record_ns'],r['issue_ns']) for r in kept)
    host_since,host_until=recordings[0][0],recordings[-1][1]
    solves=clip([(r['start_ns']-epoch,r['end_ns']-epoch) for r in events['solver']],host_since,host_until)
    report['cpu_record_solve']=overlap(recordings,solves)
    emit(folder/'cpu-union.csv',[
        dict(stream=label,begin_ns=a,end_ns=b,elapsed_ns=b-a) for label,group in
        [('record',recordings),('solve',solves),('intersection',intersect(recordings,solves))] for a,b in group])
    report['frame_stats']={}
    for key in ['frame_ms','gpu_ms','wait_ms','stage_ms','record_ms','lock_ms','driver_ms','host_wait_ms',
                'issue_to_begin_ms','completion_from_record_ms','sdk_overlap_ms','physical_overlap_ms']:
        v=[r[key] for r in kept]
        report['frame_stats'][key]={str(q):quantile(v,q) for q in [50,95,99,100]}
    report['physics_cpu']={}
    for label,source in [['solve_lock','lock_ns'],['solve_driver','driver_ns']]:
        v=[r[source]*1e-6 for r in events['solver'] if host_since<=r['start_ns']-epoch<host_until]
        if v:report['physics_cpu'][label+'_ms']={str(q):quantile(v,q) for q in [50,95,99,100]}
    report['dependency_checks']=len(selections)
    report['reused']=sum(a['publication']==b['publication'] for a,b in zip(kept,kept[1:]))
    report['tick_difference']=sum(r['sampled_tick']!=r['tick'] for r in kept)
    return finish()

def selftest():
    assert unite([(3,6),(1,3),(2,4),(8,10),(9,10),(11,11)])==[(1,6),(8,10)]
    assert clip([(0,4),(2,6),(7,8)],2,7)==[(2,6)]
    assert intersect([(1,4),(8,10)],[(3,9)])==[(3,4),(8,9)]
    assert overlap([(1,6),(8,10)],[(2,4),(5,8)])['shorter_pct']==60
    assert overlap([],[(2,4)])['shorter_pct'] is None
    events=dict(study=[dict(bits=16,period_ns=2)],clock=[
        dict(sample='start',tick=65535,qpc=1000,hz=1000000000,start_ns=999,finish_ns=1001,bound_ns=1),
        dict(sample='end',tick=9,qpc=1020,hz=1000000000,start_ns=1019,finish_ns=1021,bound_ns=1)])
    c=Calibrated(events)
    assert c.interval(dict(first=65535,last=2,bits=16,period_ns=2))==(0,6)
    for bad in [dict(first=1,last=2,bits=0,period_ns=2),dict(first=9,last=2,bits=16,period_ns=2),
                dict(first=1,last=2,bits=16,period_ns=1)]:
        try:c.interval(bad)
        except RuntimeError:continue
        raise RuntimeError('Accepted invalid timestamp')
    print('trace arithmetic passed')

if __name__=='__main__':selftest()
