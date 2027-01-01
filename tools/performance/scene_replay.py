"""Verify the scene template migration on disk before a separate A/A/candidate comparison.

Reference runs use the frozen player and its original modules. Candidate runs
exercise the actual installed DLLs as well as the timing control, if different.
None of the validation runs can enter the ordinary performance series.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys

import scene_modules
from bench import check_gpu_interval
import players
import workloads as loads
from workloads import identity, require, sha

CASES = ('rigid', 'mixed', 'cast', 'cast-4', 'cast-8', 'cast-16', 'directed')
LOGS = ('output.log', 'frame.csv', 'actors.csv', 'views.csv', 'events.jsonl')
SOLVER = 'studio_physx.dll'


def workload(path, archive):
    plan = loads.validate(path)
    require(set(plan['cases']) == set(CASES) and not plan.get('sampling'), 'Expected the seven fixed workloads')
    require(bool(loads.shader_revision(loads.spec(), plan['cases'])) == archive, 'Unexpected scene package revision')
    return plan


def library_control(reference, actual):
    """Only the local solver wrapper can have been relinked. Hold it fixed in timing."""
    dll = lambda d: {k: v for k, v in d.items() if k.endswith('.dll')}
    old, new = dll(reference), dll(actual)
    require(old.keys() == new.keys() and SOLVER in old, 'Different runtime or missing solver')
    require(all(new[k] == v for k, v in old.items() if k != SOLVER), 'Non-solver library changed')
    require(players.executable(reference) != players.executable(actual), 'Expected a different candidate')
    return {**actual, **old}


def workload_control(previous, current, a, c):
    require(a['settings'] == c['settings'], 'Changed quality, clock or warmup')
    common = lambda plan: {k: v for k, v in plan['inputs'].items()
                           if not k.endswith('.ir.json') and not k.startswith('.studio/pipelines/')}
    require(common(a) == common(c), 'Changed non-shader workload asset')
    audits = {}
    for case in CASES:
        x, y = a['cases'][case], c['cases'][case]
        stable = lambda item: {k: v for k, v in item.items() if k not in ('ir', 'shader')}
        require(stable(x) == stable(y), f'{case} workload configuration changed')
        audits[case] = scene_modules.program(previous/x['path'], current/y['path'])
    return audits


def write(path, data):
    with path.open('x', encoding='utf8') as out:
        json.dump(data, out, indent=2, ensure_ascii=False, allow_nan=False)
        out.write('\n')


def install(folder, exe, frozen, plan, binaries, override=None):
    folder.mkdir(parents=True, exist_ok=False)
    for name, digest in binaries.items():
        src = override/name if name == SOLVER and override else exe.parent/name
        players.copy_checked(src, folder/'bin'/name, digest)
    for name, digest in plan['inputs'].items():
        players.copy_checked(frozen/name, folder/'source'/name, digest)
    players.copy_checked(frozen/'workload.json', folder/'source/workload.json', sha(frozen/'workload.json'))


def command(folder, settings, cfg, sequence):
    args = players.proof_command(folder, settings, cfg)
    args[2] = str(folder.parent/'source'/cfg['path'])
    if sequence:
        args[args.index('--frames')+1] = str(cfg['frames'])
        args[args.index('--warmup')+1] = str(settings['warmup'])
        args.extend(['--every', str(settings['every'])])
    return args


def check_clocks(rows):
    for i, row in enumerate(rows):
        check_gpu_interval(i, row)
        require(all(float(row[name+'_ms']) > 0 for name in ('gpu', 'skin', 'shadow', 'surface', 'style')),
                f'Missing GPU phase at {i}')
        require(not int(row['filter_draws']) or float(row['filter_ms']) > 0,
                f'Missing filter timing at {i}')


def replay(root, archive, *, launch=False):
    plan = workload(root/'source', archive)
    settings = plan['settings']
    exe = root/'bin/studio.exe'
    report = dict(workload=identity(plan), player=players.player(exe), runs={}, checks={})
    for case in CASES:
        cfg = plan['cases'][case]
        for sequence in (False, True):
            label = case + ('-timeline' if sequence else '-continuous')
            folder = root/label
            args = command(folder, settings, cfg, sequence)
            if launch:
                folder.mkdir()
                print(root.name, label, flush=True)
                env = dict(os.environ, VK_LAYER_VALIDATE_SYNC='1')
                with (folder/'output.log').open('xb') as log:
                    result = subprocess.run(args, cwd=root, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=360)
                require(not result.returncode, f'Player failed. See {folder / "output.log"}')
            count = cfg['frames'] if sequence else 18
            every = settings['every'] if sequence else 1
            record = players.replay_stereo(folder, settings, cfg, frames=count, every=every)
            check_clocks(players.table(folder/'frame.csv', count))
            log = (folder/'output.log').read_text(encoding='utf8', errors='replace')
            require(f'rendered={count} presented={count}' in log, f'Inconsistent frame totals for {label}')
            raster = [s for s in log.splitlines() if s.startswith(('device=', 'raster_samples=', 'avatar_vertices='))]
            require(len(raster) == 3, 'Unknown GPU or scene configuration')
            report['checks'][label] = dict(**record, hardware=raster)
            report['runs'][label] = dict(command=args, files={file: sha(folder/file) for file in LOGS})
    require(report['player'] == players.player(exe) and identity(workload(root/'source', archive)) == report['workload'],
            'Dependencies changed during stereo replay')
    return report


def same_output(old, new):
    require(old.keys() == new.keys(), 'Unexpected replay coverage')
    for name in old:
        require(old[name].keys() == new[name].keys(), 'Missing retained fields in '+name)
        for key, value in old[name].items():
            require(new[name][key] == value, f'Different {key} in {name}')


def reference(root, args=None):
    if args:
        exe = args.player.resolve(strict=True)
        frozen = args.frozen.resolve(strict=True)
        require(exe.name == 'studio.exe', 'Use an installed player')
        require(not root.is_relative_to(frozen) and not root.is_relative_to(exe.parent),
                'Keep the proof outside the original program and player')
        install(root, exe, frozen, workload(frozen, True), players.player(exe))
    report = dict(exclude_from_trends=True, kind='scene-reference', reference=replay(root, True, launch=bool(args)))
    record = root/'reference.json'
    if args:
        write(record, report)
    else:
        require(loads.read(record) == report, 'Archived reference changed')
    return report['reference']


def proof(root, previous, args=None):
    baseline = reference(previous)
    old = previous/'source'
    if args:
        exe = args.player.resolve(strict=True)
        frozen = args.frozen.resolve(strict=True)
        require(exe.name == 'studio.exe', 'Use an installed player')
        require(not any(root.is_relative_to(path) for path in (previous, frozen, exe.parent)),
                'Keep the proof outside the reference, program and player')
        plan = workload(frozen, False)
        actual = players.player(exe)
        controlled = library_control(baseline['player'], actual)
        root.mkdir(parents=True, exist_ok=False)
        install(root/'actual', exe, frozen, plan, actual)
        if actual != controlled:
            install(root/'controlled', exe, frozen, plan, controlled, previous/'bin')
    source = root/'actual/source'
    installed = players.player(root/'actual/bin/studio.exe')
    candidate = library_control(baseline['player'], installed)
    audit = workload_control(old, source, workload(old, True), workload(source, False))
    audit['default'] = scene_modules.library(previous/'bin/spv', root/'actual/bin/spv')
    actual = replay(root/'actual', False, launch=bool(args))
    require(actual['player'] == installed, 'Unexpected installed dependencies')
    same_output(baseline['checks'], actual['checks'])
    tested = actual
    if installed != candidate:
        tested = replay(root/'controlled', False, launch=bool(args))
        require(tested['player'] == candidate and tested['workload'] == actual['workload'],
                'Solver control changed other inputs')
        same_output(actual['checks'], tested['checks'])
    data = dict(exclude_from_trends=True, kind='scene-proof', previous=str(previous),
                reference=sha(previous/'reference.json'), modules=audit, actual=actual,
                controlled=tested if installed != candidate else None)
    record = root/'verified.json'
    if args:
        write(record, data)
    else:
        require(loads.read(record) == data, 'Changed scene transition proof')
    return previous, root/('controlled' if installed != candidate else 'actual')


def verify(record):
    require(record.name == 'verified.json', 'Expected the controlled scene proof')
    data = loads.read(record)
    return proof(record.parent, Path(data['previous']).resolve(strict=True))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='mode', required=True)
    for name in ('reference', 'proof'):
        cmd = sub.add_parser(name)
        cmd.add_argument('--player', type=Path, required=True)
        cmd.add_argument('--frozen', type=Path, required=True)
        cmd.add_argument('--out', type=Path, required=True)
        if name == 'proof':
            cmd.add_argument('--reference', type=Path, required=True, help='Directory containing reference.json')
    sub.add_parser('verify').add_argument('record', type=Path)
    args = parser.parse_args()
    if args.mode == 'reference':
        reference(args.out.resolve(), args)
    elif args.mode == 'proof':
        proof(args.out.resolve(), args.reference.resolve(strict=True), args)
    else:
        verify(args.record.resolve(strict=True))
    print('All seven stereo workload witnesses verified')


if __name__ == '__main__':
    main()
