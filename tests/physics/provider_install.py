"""Install real scenes on a clean Windows search path and check cold solver admission."""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / 'tools'), str(ROOT / 'tests/bundle')]
import bundle as b
from relocate import isolated_environment


def run(command, folder, *, valid=True):
    process = subprocess.run(command, cwd=folder, env=isolated_environment(),
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
    text = process.stdout.decode('utf-8', errors='replace')
    b.check((process.returncode == 0) == valid, f'{command[0]} exited {process.returncode}: {text[-1600:]}')
    return text


def playback(player, target, active, *, valid=True):
    target.mkdir()
    output = run([player, '--headless', '--profile', '--frames', '12', '--fps', '30', '--every', '11',
                  '--size', '448x252', '--shadow', '256', '--metrics', 'frame.csv', '--views', 'views.csv',
                  '--sequence', 'eyes', '--no-capture'], target, valid=valid)
    if not valid:
        b.check('Cannot load solver provider' in output, f'No admission diagnostic: {output[-1300:]}')
        return
    mode = 'direct' if active else 'inactive'
    b.check('Vulkan errors=0 warnings=0 loader=0' in output and 'dropped_events=0' in output,
            f'Runtime errors: {output[-1300:]}')
    stats = re.search(r'physics steps=(\d+).+errors=0 warnings=0 sdk_submits=(\d+)', output)
    b.check('physics=' + mode in output and stats and
            all((int(n) > 0) == active for n in stats.groups()), f'Unexpected solver traffic: {output[-1300:]}')
    for filename in ('frame.csv', 'views.csv'):
        with (target / filename).open(newline='', encoding='utf-8-sig') as stream:
            rows = list(csv.DictReader(stream))
        b.check(len(rows) == 12 and [int(r['frame']) for r in rows] == list(range(12)), 'Dropped display sample')
    frames = {p.name: b.sha(p) for p in (target / 'eyes').glob('*.png')}
    expected = {f'f{i:06}{eye}.png' for i in (0, 11) for eye in ('', '-right')}
    b.check(frames.keys() == expected and
            all(frames[f'f{i:06}.png'] != frames[f'f{i:06}-right.png'] for i in (0, 11)), 'Missing stereo output')
    print(mode, stats[0], frames['f000000.png'], flush=True)
    return dict(mode=mode, counters=stats[0], eyes=frames)


def install(folder, args, scene, active):
    package = folder / scene
    src = ROOT / 'creation' / f'{scene}.ir.json'
    b.check(b.needs_solver(b.program(src.read_bytes())) == active, f'Unexpected solver demand for {scene}')
    try:
        result = b.build(package, src, args.player.parent, args.work, args.sdk)
    except ValueError as exc:
        if active and args.mode == 'NONE' and 'Missing required solver provider' in str(exc):
            b.check(not package.exists(), 'Published a partial physical package')
            print('PASS physical program refused on excluded build', flush=True)
            return dict(source=b.sha(src), refused=True)
        raise
    b.check(not (active and args.mode == 'NONE'), 'Physical package missing its solver')
    b.check(b.verify(package) == result, 'Package manifest changed')
    mode = args.mode.lower() if active or args.mode == 'BUILTIN' else 'none'
    b.check(result['native']['solver'] == mode, 'Unexpected packaged solver')
    paths = set(result['files'])
    b.check((b.SOLVER in paths) == (mode == 'module'), 'Unexpected solver module')
    b.check(bool(result['native'].get('omittedDelayImports')) == (not active and mode == 'builtin'),
            'Unexpected omitted solver imports')
    b.check(b.PHYSX.intersection(paths) == (b.PHYSX if active else set()), 'Unexpected vendor DLL set')
    b.check(any(p.startswith('licenses/PhysX-') for p in paths) == (mode != 'none'), 'Missing attribution')
    # Sum only the verified manifest payload, excluding the manifest itself.
    sizes = {name: (package / name).stat().st_size for name in paths}
    print("payload", args.mode, scene, f"registration={mode}", f"files={len(paths)}",
          f"bytes={sum(sizes.values())}", f"player={sizes[b.APP]}", f"provider={sizes.get(b.SOLVER, 0)}",
          f"sdk={sum(sizes.get(name, 0) for name in b.PHYSX)}", flush=True)
    rendered = playback(package / b.APP, folder / (scene + '-输出'), active)
    # Keep shared runtime dependencies, assets, shaders and unrelated notices
    # in the same fingerprint. Player notes describe each package's solver.
    shared = {name: entry for name, entry in result['files'].items()
              if name not in (b.APP, b.SOLVER, 'README.txt') and not name.startswith('licenses/PhysX-')}
    content = hashlib.sha256(json.dumps(shared, sort_keys=True).encode('utf8')).hexdigest()
    if mode == 'module':
        (package / b.SOLVER).rename(folder / b.SOLVER)
        try:
            b.verify(package)
        except ValueError:
            pass
        else:
            raise AssertionError('Verifier accepted a missing module')
        playback(package / b.APP, folder / '缺失 模块', True, valid=False)
    return dict(source=b.sha(src), content=content, **rendered)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--mode', choices=['MODULE', 'BUILTIN', 'NONE'], required=True)
    for key in ('work', 'player', 'sdk', 'provider-check'):
        parser.add_argument('--' + key, type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=args.work, prefix='Solver 迁移 ') as path:
        folder = Path(path)
        standalone = folder / args.provider_check.name
        shutil.copyfile(args.provider_check, standalone)
        message = run([standalone, '--missing'], folder)
        b.check(('PASS solver excluded' if args.mode == 'NONE' else 'PASS missing provider refused') in message,
                'No missing provider diagnostic')
        static = install(folder, args, 'late-train', False)
        active = install(folder, args, 'relay', True)
        report = dict(build=args.mode, player=b.sha(args.player), static=static, active=active)
        print('solver_install', json.dumps(report, sort_keys=True), flush=True)
    print('PASS installed solver', args.mode)


if __name__ == '__main__':
    main()
