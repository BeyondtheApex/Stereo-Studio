"""Paired, cross-format timing, kept outside the unchanged official trend cohorts.

Use the exact player installs, IR and modules admitted by scene_replay.py. A and
B are independent launches of the old binary. C is the controlled new renderer.
Reverse also swaps the fixed install directories. No files change during a run.
"""
from __future__ import annotations

import argparse
import json
import math
from pathlib import Path
import time

import measure
import scene_replay
import trends
from performance import players
from workloads import identity, read, require, sha

CASES = scene_replay.CASES


def trajectory(rows):
    # The validation run reads display images back for the stereo proof. The
    # timed run must have zero display readback (bench.stats enforces this).
    # Keep every other counter, version, clock, target, pose and event field.
    return players.signature([{k: v for k, v in row.items()
                               if not k.endswith('_ms') and k not in ('frame_start_ns', 'render_readback_bytes')}
                              for row in rows])


def observations(previous, proof):
    checks = read(proof)['actual']['checks']
    result = {}
    for case in CASES:
        label = case+'-timeline'
        record = checks[label]
        rows = players.table(previous/label/'frame.csv', record['frames'])
        hw = [line.replace('validation=1', 'validation=0') for line in record['hardware']]
        result[case] = dict(hardware=hw, prime=trajectory(rows[:24]), steady=trajectory(rows))
    return result


def setup(folder, proof, reverse, *, install=False):
    previous, candidate = scene_replay.verify(proof)
    require(type(reverse) is bool, 'Invalid install order')
    if install:
        require(not any(folder.is_relative_to(base) for base in (previous, proof.parent)),
                'Keep timing outside the reference and proof directories')
        folder.mkdir(parents=True, exist_ok=False)
    data = dict(kind='scene-transition', exclude_from_trends=True, deployment='installed',
                args=dict(reverse=reverse, cases=list(CASES)), proof=dict(path=str(proof), digest=sha(proof)),
                players={}, inputs={}, workloads={}, sources={}, observations=observations(previous, proof))
    plans = {}
    for tag, root in (('A', previous), ('C', candidate)):
        exe = root/'bin/studio.exe'
        target = players.launch_path(folder, data, tag).parent
        data['players'][tag] = players.player(exe)
        if install:
            for name, digest in data['players'][tag].items():
                players.copy_checked(exe.parent/name, target/name, digest)
        plan = scene_replay.workload(root/'source', tag == 'A')
        data['workloads'][tag] = identity(plan)
        # Only the scene IR and template package change. Keep the active IR
        # path, all meshes, all binary assets and every runtime DLL fixed.
        for key, digest in plan['inputs'].items():
            relative = f'inputs/{tag}/{key}' if key.endswith('.ir.json') else key
            if relative in data['inputs']:
                require(data['inputs'][relative] == digest, 'Overlapping workload assets differ')
                continue
            data['inputs'][relative] = digest
            if install:
                players.copy_checked(root/'source'/key, folder/relative, digest)
        data['sources'][tag] = {case: plan['inputs'][row['path']] for case, row in plan['cases'].items()}
        for item in plan['cases'].values():
            item['path'] = f"inputs/{tag}/" + item['path']
        plans[tag] = plan
    data['players']['B'] = data['players']['A']
    data['sources']['B'] = data['sources']['A']
    plans['B'] = plans['A']
    players.installed(folder, data)
    require(all(sha(folder/name) == digest for name, digest in data['inputs'].items()), 'Changed timing inputs')
    return data, plans


def trial_order(rounds, reverse):
    prime = [(case, tag, -1) for case in CASES for tag in 'AC']
    trials = list(trends.schedule(CASES, rounds, reverse=reverse))
    return prime + trials


def run(args):
    folder = args.out.resolve()
    proof = args.proof.resolve(strict=True)
    order = trial_order(args.rounds, args.reverse)
    machine = measure.machine(args.cpu)
    data, plans = setup(folder, proof, args.reverse, install=True)
    data.update(cpu=args.cpu, machine=machine, rounds=args.rounds, trials=[])
    start = time.perf_counter()
    for case, tag, rep in order:
        context = dict(data, caseSources=data['sources'][tag])
        row = measure.run(folder, context, case, tag, rep, plans[tag], args.timeout)
        data['trials'].append(row)
    data['elapsed'] = time.perf_counter()-start
    raw = folder/'measurements.json'
    scene_replay.write(raw, data)
    report = check(raw)
    scene_replay.write(folder/'report.json', report)
    return report


def validate_trial(folder, expected, data, plan, trial):
    case, tag, rep = expected
    cfg, settings = plan['cases'][case], plan['settings']
    name = f'{case}-{tag}-{rep:02d}'
    root = folder/name
    require((trial['case'], trial['version'], trial['rep']) == expected and trial['log'] == name,
            'Unexpected trial order or measurement folder')
    require(trial['source'] == data['sources'][tag][case], 'Wrong IR selected for '+name)
    frames, warmup = (cfg['frames'], settings['warmup']) if rep >= 0 else (24, 0)
    expected_args = [str(players.launch_path(folder, data, tag)), '--program', str(folder/'active.ir.json'),
                     '--headless', '--size', settings['size'], '--fps', str(settings['fps']),
                     '--rate', str(settings['rate']), '--workers', '0', '--frames', str(frames),
                     '--warmup', str(warmup), '--prewarm', '--prewarm-frames', '--no-capture',
                     *cfg['flags'], '--metrics', str(root/'frame.csv')]
    require(trial['command'] == expected_args, 'Changed timing command for '+name)
    log = (root/'output.log').read_text(encoding='utf8', errors='replace')
    hardware = [s for s in log.splitlines() if s.startswith(('device=', 'raster_samples=', 'avatar_vertices='))]
    witness = data['observations'][case]
    physics = 'direct' if read(folder/cfg['path'])['world']['physics'] or {'--pad','--fluid'}.intersection(cfg['flags']) else 'inactive'
    require(hardware == trial['hardware'] == witness['hardware'] and len(hardware) == 3 and 'validation=0' in hardware[0]
            and 'Vulkan errors=0 warnings=0' in log and 'dropped_events=0' in log
            and f"raster_samples={cfg['samples']} " in log and f' physics={physics} frames={frames}' in log
            and f"extent={settings['size']}x2 shadow=2048 rate={settings['rate']}" in log
            and f'rendered={frames} presented={frames}' in log, 'Quality, device or workload mismatch '+name)
    require(trial['host']['logical_processors'] == data['machine']['logical'] and
            math.isfinite(trial['elapsed']) and trial['elapsed'] > 0, 'Wrong CPU topology or process duration')
    csv = root/'frame.csv'
    rows = players.table(csv, frames)
    scene_replay.check_clocks(rows)
    require(trajectory(rows) == witness['prime' if rep < 0 else 'steady'],
            'Timed simulation differs from validated stereo proof '+name)
    values, state = trends.summarize(csv, dict(settings, warmup=warmup), frames, trial['host'])
    scopes = set()
    values.update(trends.interval(log, warmup, frames-warmup, scopes))
    require(scopes == {2} and trends.INTERVAL.keys() <= values.keys(), 'Incomplete steady-state counters')
    return dict(hardware=hardware, state=state), values, [name, sha(csv), sha(root/'output.log')]


def assess(controls, binaries, settings):
    a, b, c = (controls[tag] for tag in 'ABC')
    baseline = trends.aggregate(a, b, a)
    candidate = trends.aggregate(a, b, c)
    points = [dict(binary=players.executable(binaries['A']), values=baseline),
              dict(binary=players.executable(binaries['C']), values=candidate)]
    status = {k: trends.changes(points, k) for k in candidate}
    required = {k for k, spec in trends.COLUMNS.items() if spec['gate']}
    require(required <= candidate.keys(), 'Missing gate counters')
    failures = sorted(k for k in required if status[k]['flag'] in ('regression', 'drift'))
    flagged = {k: s['flag'] for k, s in status.items() if s['flag'] in ('review', 'regression', 'drift')}
    limit = settings['budgetMs'] * .7
    headroom = {k: trends.rounded(limit-candidate[k]['value'])
                for k in ('frame_p95', 'frame_p99', 'busy', 'gpu', 'intervalMain')}
    failures.extend('headroom:'+k for k in headroom if k != 'frame_p99' and candidate[k]['value'] > limit)
    return dict(reference=baseline, candidate=candidate, status=status,
                alerts=flagged, headroomMs=headroom, gate=failures)


def check(path):
    data = read(path)
    folder = path.parent
    baseline, plans = setup(folder, Path(data['proof']['path']), data['args']['reverse'])
    require(all(data[k] == v for k, v in baseline.items()), 'Changed proof, installation or workload')
    hw = data['machine']
    require((hw['model'] == data['cpu'] or hw['model'].startswith(data['cpu']+' '))
            and hw['logical'] > 0 and hw['family'], 'Unexpected machine')
    order = trial_order(data['rounds'], data['args']['reverse'])
    require(len(order) == len(data['trials']), 'Wrong number of independent processes')
    raw = {case: {tag: [] for tag in 'ABC'} for case in CASES}
    identities, evidence = {}, []
    for expected, trial in zip(order, data['trials'], strict=True):
        case, tag, rep = expected
        signature, values, inputs = validate_trial(folder, expected, data, plans[tag], trial)
        evidence.append(inputs)
        key = (case, rep < 0)
        require(signature == identities.setdefault(key, signature), 'Changed geometry, device or simulation in '+case)
        if rep >= 0:
            raw[case][tag].append(values)
    results = {case: dict(**identities[case, False], **assess(raw[case], data['players'], plans['A']['settings']))
               for case in CASES}
    return dict(exclude_from_trends=True, measurements=sha(path), proof=data['proof']['digest'],
                policy=identity(trends.COLUMNS), evidence=identity(evidence), cases=results)


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    sub = cli.add_subparsers(dest='mode', required=True)
    start = sub.add_parser('run')
    start.add_argument('--proof', type=Path, required=True)
    start.add_argument('--out', type=Path, required=True)
    start.add_argument('--cpu', required=True)
    start.add_argument('--rounds', type=int, default=4)
    start.add_argument('--reverse', action='store_true')
    start.add_argument('--timeout', type=int, default=150)
    verify = sub.add_parser('check')
    verify.add_argument('measurements', type=Path)
    for cmd in (start, verify):
        cmd.add_argument('--gate', action='store_true')
    args = cli.parse_args()
    if args.mode == 'run':
        report = run(args)
    else:
        path = args.measurements.resolve(strict=True)
        report = check(path)
        require(read(path.parent/'report.json') == report, 'Report no longer matches measurements')
    for case, row in report['cases'].items():
        print(case, json.dumps({k: row['candidate'][k]['value'] for k in
                               ['frame_p50', 'frame_p95', 'gpu', 'intervalMain']}), 'gate', row['gate'])
    if args.gate and any(row['gate'] for row in report['cases'].values()):
        raise SystemExit('Scene transition gate failed')


if __name__ == '__main__':
    main()
