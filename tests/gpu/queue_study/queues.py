"""Run paired trials or verify an existing archive against its inputs without submitting work."""
from pathlib import Path
import argparse,csv,hashlib,json,math,os,re,shutil,statistics as st,subprocess,sys,time
from trace_metrics import summarize,write_csv,quantile,require
def digest(path):return hashlib.sha256(path.read_bytes()).hexdigest()
def save(path,obj):path.write_text(json.dumps(obj,indent=2,allow_nan=False),encoding='utf8')
def read(path):return json.loads(path.read_text(encoding='utf8'))
def track(folder):
    return {str(p.relative_to(folder)):digest(p) for p in sorted(folder.rglob('*')) if p.is_file()}
def freeze(args):
    root=args.work
    observer=args.observer or root/'observer'
    source=(args.source or root/'assembly/bin').resolve()
    require((source/'studio.exe').is_file(),'Missing executable',source)
    pinned=digest(observer/'PhysX_64.dll')
    out=root/args.group
    out.mkdir()
    shipping=out/'stock'
    instrumented=out/'observer'
    shutil.copytree(source,shipping,ignore=lambda d,n:[f for f in n if f.lower().endswith(('.pdb','.ilk','.lib','.exp')) or (f.lower().endswith('.exe') and f.lower()!='studio.exe')])
    shutil.copytree(shipping,instrumented)
    for dll in observer.glob('PhysX*.dll'):
        if (instrumented/dll.name).is_file():shutil.copyfile(dll,instrumented/dll.name)
    require(digest(instrumented/'PhysX_64.dll')==pinned and pinned!=digest(shipping/'PhysX_64.dll'),'Wrong observer path')
    stock=track(shipping)
    alt=track(instrumented)
    changed=[f for f,h in stock.items() if alt.get(f)!=h]
    require(changed and stock.keys()==alt.keys() and all(f.startswith('PhysX') and f.endswith('.dll') for f in changed),'Unrelated changes')
    manifest=dict(study=args.study,source=str(source),stock=stock,observer=alt,changed=changed)
    if args.program:
        program=args.program.resolve()
        paths=[program,*sorted((program.parent/'.studio').rglob('*.spv'))]
        manifest.update(program=str(program),input_hashes={str(p):digest(p) for p in paths})
    save(out/'manifest.json',manifest)
    print(args.group,changed,stock['studio.exe'],len(stock))

def check(folder,manifest):
    for mode in ['stock','observer']:
        paths=manifest[mode]
        for rel,h in paths.items():
            require(digest(folder/mode/rel)==h,'Frozen binary drift',mode,rel)
    for file,h in manifest.get('input_hashes',{}).items():require(digest(Path(file))==h,'Input drift',file)

def observation(path,warm,count,live):
    rows=list(csv.DictReader(path.with_suffix('.csv').open(encoding='utf8',newline='')))
    require(len(rows)==count and [int(r['frame']) for r in rows]==list(range(count)),'Missing frame or order',path)
    kept=rows[warm:]
    rigid=['frame','draws','render_upload_bytes','render_readback_bytes']
    if not live:rigid+=['version','tick','sim_steps','device_steps','host_steps']
    fingerprint=[[r[k] for k in rigid] for r in kept]
    result={}
    for key in ['wait_ms','submit_ms','frame_ms','gpu_ms']:
        data=[float(r[key]) for r in kept]
        require(all(math.isfinite(x) and x>=0 for x in data),'Bad metric',key)
        for q in (50,95,99,100):result[key+str(q)]=quantile(data,q)
        size=len(data)//3
        result[key+'_drift95']=quantile(data[-size:],95)-quantile(data[:size],95)
        if key=='frame_ms':result['over_budget']=sum(x>1000/90 for x in data)
    ticks=[int(r['tick']) for r in kept]
    result['ticks']=ticks[-1]-ticks[0]
    result['visible_advances']=sum(a!=b for a,b in zip(ticks,ticks[1:]))
    result['physics_steps']=sum(int(r['sim_steps']) for r in kept)
    # The frame CPU interval excludes the outer headless realtime pacing.
    # Capture cadence and the physical publication selected at the sample.
    age=[(float(r['time_s'])-float(r['sim_s']))*1e3 for r in kept]
    dt=[(int(b['frame_start_ns'])-int(a['frame_start_ns']))*1e-6 for a,b in zip(kept,kept[1:])]
    require(all(v>0 for v in dt),'Missing or unordered host timestamps')
    result['future_by_ms']=sum(v<-.001 for v in age)
    result['double_period']=sum(v>2*1000/90 for v in dt)
    for q in [50,95,99,100]:
        result['age_ms'+str(q)]=quantile(age,q)
        result['interval_ms'+str(q)]=quantile(dt,q)
    require(result['ticks']>0,'Simulation did not advance',path)
    return result,fingerprint

class Script:
    def __init__(self,args):
        self.args=args
        root=args.work
        self.device=None
        self.package=root/args.group
        self.manifest=read(self.package/'manifest.json')
        require(self.manifest.get('study',args.study)==args.study,'Wrong queue experiment')
        self.out=root/args.tag
        self.n=args.frames
        self.w=args.warmup
        self.live_inputs='program' in self.manifest
        require(self.n-self.w>=3 and self.w>=0,'Not enough frames')
        if not args.replay:
            self.out.mkdir()
            save(self.out/'schedule.json',{k:str(v) if isinstance(v,Path) else v for k,v in vars(args).items()})
        else:
            saved=read(self.out/'schedule.json')
            for key in ('mode','group','frames','warmup','pairs','controls','delivery','cases'):
                require(saved[key]==getattr(args,key),'Replay parameters do not match',key)
        self.started=time.monotonic()
        self.scores={}
        self.raw=[]
        check(self.package,self.manifest)
    def take(self,path,case,route):
        args=self.args
        n,w=self.n,self.w
        live=case.startswith('live-')
        profile=args.mode in ['trace','validate']
        sdk=args.mode=='trace'
        validate=args.mode=='validate'
        pkg=self.package/('observer' if sdk else 'stock')
        base=[str(pkg/'studio.exe'),'--headless','--size','1920x1080','--shadow','1024','--fps','90','--rate','120',
              '--workers','4','--prewarm-frames','--parallel-frame','--interpolate-physics',
              '--frames',str(n),'--warmup',str(w),'--metrics',str(path.with_suffix('.csv'))]
        if live:
            require(self.live_inputs,'Realtime program required')
            base+=['--program',self.manifest['program'],'--preset','live','--time','0']
        else:base+=['--pipeline-simulation']
        if case.endswith('mixed'):base+=['--pad','--fluid']
        if profile:base+=['--profile']
        if validate:
            base+=['--validate']
            if not live:base+=['--shot',str(path.with_suffix('.png'))]
        env=dict(os.environ)
        for key in ['STUDIO_QUEUE_STUDY','STUDIO_QUEUE_OBSERVER','STUDIO_SUBMISSION_TRACE','STUDIO_GPU_TRACE',
                    'VK_LAYER_VALIDATE_SYNC','VK_INSTANCE_LAYERS','VK_LOADER_LAYERS_ENABLE']:
            env.pop(key,None)
        selected={}
        if route!='off':selected['STUDIO_QUEUE_STUDY']=route
        if validate:selected['VK_LAYER_VALIDATE_SYNC']='1'
        if profile:selected['STUDIO_SUBMISSION_TRACE']='1'
        if sdk:selected['STUDIO_QUEUE_OBSERVER']=str(pkg/'PhysX_64.dll')
        env.update(selected)
        options=dict(args=base,env=selected,exe=self.manifest[pkg.name]['studio.exe'])
        if not args.replay:
            save(path.with_suffix('.json'),options)
            with path.with_suffix('.log').open('wb') as f:
                r=subprocess.run(base,stdout=f,stderr=subprocess.STDOUT,timeout=35,env=env)
            if r.returncode:
                print(path.with_suffix('.log').read_text(errors='replace')[-1600:])
                r.check_returncode()
        else:require(options==read(path.with_suffix('.json')),'Command mismatch',path)
        text=path.with_suffix('.log').read_text(encoding='utf8')
        device=next(line for line in text.splitlines() if line.startswith('device='))
        require('validation='+str(int(validate)) in device,'Unexpected validation setting',device)
        if self.device is None: self.device=device
        require(device==self.device,'Device or driver changed',device)
        require('Vulkan errors=0 warnings=0' in text,'Vulkan diagnostics',path)
        require(('gpu_submit ' in text)==profile and ('gpu_study ' in text)==(route!='off'),'Trace route',path)
        if route!='off':
            require(f'split={int(route in ["compute","split"])}' in text,'Wrong route')
        if args.study=='compute' and route!='off':
            fields=dict(re.findall(r'(\w+)=(\d+)',next(line for line in text.splitlines() if line.startswith('queue_families '))))
            require(int(fields['concurrent'])==int(route in ['family','compute']),'Wrong allocation mode')
            if route in ['family','compute']:
                require(int(fields['candidate_flags'])&3==2 and fields['candidate']!=fields['graphics'],'Queue family capabilities')
                require((fields['selected']!=fields['graphics'])==(route=='compute'),'Wrong candidate routing')
        if live:require('simulation_clock=realtime display_clock=wall' in text,'Missing live clock')
        report,fingerprint=observation(path,w,n,live)
        if profile:
            diag=summarize(path,route,n,w,sdk,replay=args.replay)
            report['markers']=diag['empty_markers']
            report['releases']=diag['releases']
            if sdk:
                o=diag['gpu_all']
                report.update(graphics_pct=o['left_pct'],physics_pct=o['right_pct'],shorter_pct=o['shorter_pct'],
                              intersection_ms=o['intersection_ms'],record_ms95=diag['frame_stats']['record_ms']['95'])
        if validate:report['shot']=digest(path.with_suffix('.png'))+digest(path.with_name(path.name+'-right.png')) if not live else ''
        log=next(line for line in text.splitlines() if line.startswith('rendered='))
        result=dict(re.findall(r'(\w+)=([0-9.]+)',log))
        require(int(result['rendered'])==n and int(result['presented'])==n and int(result['dropped_events'])==0,
                'Lost frame or event',path)
        report['wall_ms']=float(result['wall_ms'])
        return report,fingerprint
    def pair(self,case,mode,index):
        order=['A','B'] if index%2==0 else ['B','A']
        routes={'split':dict(A='family',B='compute'),'null':dict(A='family',B='family'),
                'marker':dict(A='shared',B='family')}[mode]
        if self.args.study=='same':
            routes={'split':dict(A='shared',B='split'),'null':dict(A='shared',B='shared'),
                    'marker':dict(A='off',B='shared')}[mode]
        arms={}
        for arm in order:
            path=self.out/f'{case}-{mode}-{index}-{arm}'
            arms[arm]=self.take(path,case,routes[arm])
        (a,left),(b,right)=arms['A'],arms['B']
        if left!=right:
            divergence=next(((x,y) for x,y in zip(left,right) if x!=y),None)
            raise RuntimeError(f'Work changed {case} {mode} {index} {divergence!r}')
        if 'shot' in a:require(a['shot']==b['shot'],'Capture mismatch',case,index)
        if 'markers' in a and not case.startswith('live'):
            require((a['markers'],a['releases'])==(b['markers'],b['releases']),'Publication count mismatch')
        for arm,values in zip(['A','B'],[a,b]):
            self.raw.append(dict(case=case,mode=mode,index=index,order=''.join(order),arm=arm,route=routes[arm],**values))
        return a,b
    def measure(self):
        ns=self.args
        jobs=[('split',ns.pairs)]
        if ns.mode=='compare':jobs.extend([('null',ns.controls),('marker',ns.delivery)])
        cases=ns.cases
        series={}
        # Interleave case order and both pair directions to limit systematic drift.
        for i in range(max(n for _,n in jobs)):
            for label,n in jobs:
                if i>=n:continue
                for case in cases[::(-1)**i]:
                    a,b=self.pair(case,label,i)
                    tag=case+'-'+label
                    pairs=series.setdefault(tag,[])
                    pairs.append((a,b))
                    aggregate={}
                    for key in a:
                        if key=='shot':continue
                        x=[a[key] for a,_ in pairs]
                        y=[b[key] for _,b in pairs]
                        diff=[v-u for u,v in zip(x,y)]
                        aggregate[key]=[st.median(x),st.median(y),st.median(diff),sum(d<0 for d in diff),
                                        sum(d>0 for d in diff),max(x),max(y),sum(x),sum(y)]
                    self.scores[tag]=aggregate
                    if not ns.replay:
                        save(self.out/'scores.json',self.scores)
                        write_csv(self.out/'runs.csv',self.raw)
                    print(tag,i+1,round(time.monotonic()-self.started,1),'tail',*[round(v,4) for v in aggregate['frame_ms95'][:3]],
                          'overlap',*[round(v,2) for v in aggregate.get('graphics_pct',[])[:2]],flush=True)
        check(self.package,self.manifest)
        if ns.replay:
            require(read(self.out/'scores.json')==self.scores,'Aggregate mismatch')
        print('complete',len(self.raw),round(time.monotonic()-self.started,2),flush=True)
def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('mode',choices=['freeze','validate','trace','compare'])
    parser.add_argument('group')
    parser.add_argument('tag',nargs='?',default='test')
    parser.add_argument('--source',type=Path)
    parser.add_argument('--observer',type=Path)
    parser.add_argument('--study',required=True,choices=['same','compute'])
    parser.add_argument('--work',type=Path,required=True)
    parser.add_argument('--program',type=Path)
    parser.add_argument('--frames',type=int,default=180)
    parser.add_argument('--warmup',type=int,default=45)
    parser.add_argument('--pairs',type=int,default=1)
    parser.add_argument('--controls',type=int,default=0)
    parser.add_argument('--delivery',type=int,default=0)
    parser.add_argument('--cases',nargs='+',default=['rigid','mixed'],
                        choices=['rigid','mixed','live-rigid','live-mixed'])
    parser.add_argument('--replay',action='store_true')
    args=parser.parse_args()
    args.work=args.work.resolve(strict=True)
    for key in [args.group,args.tag]:
        require(re.fullmatch('[a-zA-Z0-9_-]+',key),'Expected a local directory name',key)
    require(args.pairs>0 and min(args.delivery,args.controls)>=0,'Invalid trial count')
    require(len(set(args.cases))==len(args.cases),'Repeated workload')
    require(not(args.mode=='freeze' and args.replay),'Cannot replay a freeze')
    if args.mode=='freeze':freeze(args)
    else:Script(args).measure()
if __name__=='__main__':main()
