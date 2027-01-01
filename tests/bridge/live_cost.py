"""Measure the clocked bridge at fixed 120/90 Hz, keeping diagnostics in separate processes."""
import argparse
import csv
import json
from pathlib import Path
import shutil
import statistics as st
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2]/'tools'))
from performance import trends
from performance.host import HostCapture
import live
from paired import digest, dump, require, runtime, calls, samples, schedule

CASES = (('binding', 'direct', 'ecs'), ('consumers', 'ecs', 'outputs'))
ROLES = ('base', 'repeat', 'candidate')
LIMIT = 1000/90
WARM = 90
FILES = ('samples.csv', 'warmup.csv', 'report.json', 'host.json', 'run.log')


def read(path):
    return json.loads(path.read_text(encoding='utf8'))


def manifest(base):
    return {p.relative_to(base).as_posix(): digest(p) for root in ('bin', 'programs')
            for p in sorted((base/root).rglob('*')) if p.is_file()}


def programs(base):
    return base/'bin/studio_live_bridge.exe', base/'bin/studio_event_source.dll', base/'programs'


def prepare(args, base):
    if args.build:
        dest = base/'bin'
        dest.mkdir(parents=True)
        src = args.build.resolve()
        for path in [src/'native/studio_event_source.dll', src/'src/physics/studio_live_bridge.exe',
                     *sorted((src/'src/physics').glob('*.dll'))]:
            shutil.copy2(path, dest/path.name)
        live.build(args.node, base/'programs')
    exe, library, root = programs(base)
    signature = manifest(base)
    for name, h in read(root/'fingerprints.json').items():
        require(signature.get('programs/'+name) == h, 'Modified program', name)
    single = read(root/'Single.ir.json')['pipelines']
    multi = read(root/'Multi.ir.json')['pipelines']
    require(len(single) == 1 and single == multi[:1], 'Changed primary graph')
    live.verify(exe, library, root, base/'validation')
    api = {}
    for mode in live.MODES:
        folder = base/'trace'/mode
        live.execute(exe, library, root, folder, mode, 'api', 0, 12)
        api[mode] = calls(folder)
    for key in ('vkQueueSubmit', 'vkQueueSubmit2', 'vkCmdDraw', 'vkCmdCopyBuffer', 'vkCmdCopyImageToBuffer',
                'vkAllocateMemory', 'vkCreateGraphicsPipelines', 'vkCreateComputePipelines'):
        require(api['direct'][key] == api['ecs'][key], 'Changed binding work', key)
    require(api['direct']['vkCmdDraw'] == 12 and api['outputs']['vkCmdDraw'] == 58
            and api['outputs']['vkCmdCopyImageToBuffer']-api['ecs']['vkCmdCopyImageToBuffer'] == 1,
            'Recomputed front or redundant photo readback', api)
    dump(base/'validated.json', dict(files=signature, api=api, fronts=digest(base/'validation/verified.json')))
    print('Verified fronts and API calls', flush=True)


def validate(base):
    data = read(base/'validated.json')
    require(data['files'] == manifest(base) and data['fronts'] == digest(base/'validation/verified.json'),
            'Modified binaries or verification')
    return digest(base/'validated.json')


def collect(base, batch, rounds, count):
    require(rounds >= 6 and rounds % 6 == 0 and 360 <= count <= 9900 and count % 90 == 0,
            'Expected full rotation and whole simulated seconds')
    signature = validate(base)
    batch.mkdir()
    exe, library, root = programs(base)
    records = []
    for kind in ('measure', 'timing'):
        for case, turn, role, mode in schedule(CASES, rounds):
            label = f'{kind}-{turn}-{case}-{role}'
            dest = batch/label
            dest.mkdir()
            cmd = [exe, root, library, mode, kind, str(WARM), str(count)]
            with (dest/'run.log').open('wb') as log, subprocess.Popen(
                    cmd, cwd=dest, env=runtime(kind), stdout=log, stderr=subprocess.STDOUT) as player:
                try:
                    require(player.wait(timeout=120) == 0, 'Failed', dest)
                except subprocess.TimeoutExpired:
                    player.kill()
                    raise
                dump(dest/'host.json', HostCapture(player).result())
            records.append(dict(label=label, case=case, turn=turn, role=role, mode=mode, kind=kind,
                                files={name: digest(dest/name) for name in FILES}))
            print(label, mode, flush=True)
    require(signature == validate(base), 'Setup changed')
    dump(batch/'runs.json', dict(rounds=rounds, warm=WARM, frames=count, verified=signature, records=records))


def percent(values):
    return dict(p50=st.median(values), p95=trends.percentile(values), p99=trends.percentile(values, .99),
                mean=st.fmean(values), worst=max(values))


def costs(rows, kind, host, log):
    def col(key):
        return trends.numbers([r[key] for r in rows])
    if kind == 'timing':
        return dict(gpu=trends.percentile(col('graphicsMs')), gpu99=trends.percentile(col('graphicsMs'), .99))
    wall = col('wallMs')
    data = dict(frame_p50=st.median(wall), frame_p95=trends.percentile(wall),
                frame_p99=trends.percentile(wall, .99), frame_worst=max(wall),
                miss=sum(v > LIMIT for v in wall)*100/len(wall),
                busy=trends.percentile([r['wallMs']-r['waitMs'] for r in rows]),
                physics=trends.percentile(col('solverMs')), pose_stage=trends.percentile(col('poseMs')),
                submit=trends.percentile(col('recordMs')),
                upload=st.fmean(r['uploads']+r['tableBytes'] for r in rows)/1024,
                readback=st.fmean(col('readbacks'))/1024, copy=st.fmean(col('copies'))/1024)
    for name, (_, field, _, _, factor) in trends.HOST.items():
        if host.get(field) is not None:
            data[name] = host[field]/factor/((WARM+len(rows)) if name in ('cpu','cycles','user','kernel') else 1)
    scopes = set()
    data.update(trends.interval(log, WARM, len(rows), scopes))
    require(scopes == {2} and trends.INTERVAL.keys() <= data.keys() and
            {'peak','commit','cycles','cpu'} <= data.keys(), 'Incomplete host measurements')
    return data


def process(folder, record, frames):
    require({name: digest(folder/name) for name in FILES} == record['files'], 'Modified observation', folder)
    log = (folder/'run.log').read_text(encoding='utf8', errors='replace')
    devices = [s for s in log.splitlines() if s.startswith('device=')]
    require(len(devices) == 1 and 'validation=0' in devices[0], 'Missing production device')
    rows = samples(folder, WARM, frames)
    with (folder/'warmup.csv').open(encoding='utf8', newline='') as f:
        warm = [{k: float(v) for k,v in row.items()} for row in csv.DictReader(f)]
    require([r['index'] for r in warm] == list(range(WARM)), 'Missing initialization')
    info = read(folder/'report.json')
    kind, mode = record['kind'], record['mode']
    n = WARM+frames
    ticks = n*4//3
    multi = mode == 'outputs'
    require(info['frames'] == n and info['mode'] == mode and info['ticks'] == info['worldSteps'] == ticks and
            info['boundBytes'] == n*112 and info['tableBytes'] == 65536+(ticks-1)*16 and
            info['tileRanges'] == ticks and len(info['poses']) == 32, 'Wrong counter', folder)
    for key, expected in dict(monitor=n, meter=n//3, finder=n//6, photos=n//30,
                              events=n//3+n//30, merged=n//3).items():
        require(info[key] == (expected if multi else 0), 'Wrong schedule', key, folder)
    for row in warm+rows:
        i = int(row['index'])
        tick = (i+1)*4//3
        steps = tick-i*4//3
        photo = i%30+1 if multi and i%30 < 2 else 0
        extra = int(multi)*(1+int(i%6 == 0)+int(i%3 == 0)+int(photo != 0))
        require(row['tick'] == tick and row['sequence'] == i+1 and row['steps'] == steps and
                row['submissions'] == 1+extra and row['draws'] == 1+extra+2*int(multi) and
                row['photo'] == photo and row['readbacks'] == (921600 if photo == 2 else 0) and
                row['copies'] == 0 and row['ranges'] == steps and
                row['tableBytes'] == (16*steps if i else 65536),
                'Unexpected per-frame work', folder, i)
        if kind == 'timing':
            parts = ['frontGpuMs', 'monitorMs', 'finderMs', 'meterMs', 'cameraMs']
            require(row['frontGpuMs'] > 0 and row['solverGpuMs'] > 0 and row['sdkSubmits'] > 0 and
                    abs(row['graphicsMs']-sum(row[k] for k in parts)) < 1e-6, 'Missing profiling', i)
        else:
            require(not row['graphicsMs'] and not row['solverGpuMs'], 'Unexpected timing in wall measurement')
    require(all(not (r['allocations'] or r['builds'] or r['uploads']) for r in rows), 'Unexpected warm work')
    def series(key):
        return [r[key] for r in rows]
    stats = {key:percent(series(key)) for key in rows[0] if key.endswith('Ms')}
    for key in ('meterMs','cameraMs','finderMs'):
        if multi and kind == 'timing':
            stats[key+'Active'] = percent([v for v in series(key) if v > 0])
    sums = {key:sum(series(key)) for key in ('sdkSubmits','draws','submissions','barriers','ranges',
            'tableBytes','readbacks','descriptors','allocations','hits','builds','copies','uploads')}
    for key in ('sdkPeak','allocationCount','allocationBytes','blocks','loadMs'):
        sums[key] = info[key]
    return dict(stats=stats, counters=sums, frame50=warm[50], device=devices[0],
                poses=info['poses'], metrics=costs(rows, kind, read(folder/'host.json'), log))


def compare(metrics, modes):
    a,b,c = metrics
    control = dict(binary=modes[0], values=trends.aggregate(a,b,a))
    candidate = dict(binary=modes[1], values=trends.aggregate(a,b,c))
    flags = {key:trends.changes([control,candidate],key) for key in control['values']}
    return dict(control=control, candidate=candidate, flags=flags)

def check(base, batch):
    runs = read(batch/'runs.json')
    require(runs['verified'] == validate(base) and runs['warm'] == WARM, 'Changed configuration')
    expected = [(kind, *entry) for kind in ('measure','timing') for entry in schedule(CASES, runs['rounds'])]
    require(runs['rounds'] >= 6 and runs['rounds'] % 6 == 0 and
            expected == [tuple(r[k] for k in ('kind','case','turn','role','mode')) for r in runs['records']],
            'Incomplete rotation')
    data = dict(batch=digest(batch/'runs.json'), policy=digest(Path(trends.__file__)), frames=runs['frames'],
                cases={}, failures=[])
    processes = {}
    for r in runs['records']:
        require(r['label'] == '{kind}-{turn}-{case}-{role}'.format(**r), 'Process mismatch')
        obs = process(batch/r['label'], r, runs['frames'])
        require(obs['device'] == data.setdefault('device', obs['device']) and
                obs['poses'] == data.setdefault('poses', obs['poses']), 'Device or poses changed', r['label'])
        processes[r['label']] = obs
    dump(batch/'processes.json', processes)
    for case, left, right in CASES:
        branch = data['cases'][case] = {}
        for kind in ('measure','timing'):
            groups = [[processes[f'{kind}-{n}-{case}-{role}'] for n in range(runs['rounds'])] for role in ROLES]
            verdict = compare([[r['metrics'] for r in group] for group in groups], (left, right))
            extras = {}
            for key in groups[0][0]['stats']:
                for stat in ('p50','p95','p99','worst'):
                    a,b,c = ([r['stats'][key][stat] for r in g] for g in groups)
                    pairs = [z-x for x,z in zip(a,c,strict=True)]
                    extras[key+'_'+stat] = dict(base=st.median(a), repeat=st.median(b), candidate=st.median(c),
                        paired=st.median(pairs), twin=st.median(z-y for y,z in zip(b,c,strict=True)),
                        noise=trends.percentile([abs(x-y) for x,y in zip(a,b,strict=True)]),
                        up=sum(z>max(x,y) for x,y,z in zip(a,b,c,strict=True)), worst=max(c))
            verdict['details'] = extras
            verdict['counters'] = counters = {role:{k:st.median(r['counters'][k] for r in g)
                    for k in g[0]['counters']} for role,g in zip(ROLES, groups, strict=True)}
            if case == 'binding':
                for g in groups:
                    require(all(all(v == counters['base'][k] for k,v in r['counters'].items() if k != 'loadMs')
                                for r in g), 'Unexpected change in resources or calls')
                for key, value in verdict['flags'].items():
                    if value['flag'] in ('regression','drift') and trends.COLUMNS[key]['gate']:
                        data['failures'].append([case, kind, key])
            if kind == 'measure':
                for name in ('wallMs','frontMs'):
                    value = extras[name+'_p95']['candidate']
                    verdict[name+'Budget'] = dict(p95=value, limit=LIMIT, within=value <= LIMIT,
                        reserve30=LIMIT*.7, withinReserve=value <= LIMIT*.7)
                    if value > LIMIT:
                        data['failures'].append([case,kind,name])
            branch[kind] = verdict
            fields = (('wallMs','frontMs','renderMs','adapterMs') if kind == 'measure' else
                      ('graphicsMs','frontGpuMs','solverGpuMs'))
            print(case, kind, {key:extras[key+'_p95'] for key in fields})
    dump(batch/'trends.json', data)
    require(not data['failures'], 'Live regression', data['failures'])


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--out', type=Path, required=True)
    p.add_argument('--build', type=Path, help='Integrated CMake output with the live target and providers')
    p.add_argument('--node', default='node')
    p.add_argument('--batch', default='paired01')
    p.add_argument('--rounds', type=int, default=6)
    p.add_argument('--frames', type=int, default=720)
    p.add_argument('action', choices=('prepare','collect','check','all'))
    args = p.parse_args()
    base = args.out.resolve()
    batch = base/args.batch
    if args.action in ('prepare', 'all'):
        prepare(args, base)
    if args.action in ('collect', 'all'):
        collect(base, batch, args.rounds, args.frames)
    if args.action in ('check', 'all'):
        check(base, batch)
