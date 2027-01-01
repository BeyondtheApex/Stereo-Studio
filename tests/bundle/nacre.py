"""Rebuild Nacre's local offline release. Execute only freshly built trusted players with --exercise.

--audit is read-only and checks existing files without extracting an archive or running a player.
All measurements refer to one Windows installation, one GPU driver and a matched build tree.
"""
from __future__ import annotations

import argparse
import csv
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import zipfile

from relocate import ROOT, b, isolated_environment

PREVIEW = {
    'Play': '--view left --size 1600x900 --window 1280x720',
    'Stereo': '--view pair --size 1280x720 --window 1280x360',
}
FILM = '--headless --exact --time 1.30 --fps 60 --rate 120 --frames 84 --size 1920x1080 --prewarm --workers 4 --shadow 2048 --no-capture'
PHOTO = '--headless --exact --time 1.4 --fps 60 --rate 120 --frames 70 --size 1920x1080 --depth'
TIMES = (1.50, 1.80, 2.05, 2.25, 2.55)
FILES = {'linear.exr', 'left.dng', 'left.png', 'right.dng', 'right.png'}
COSTS = {'admissionMs', 'copyMs', 'queueMs', 'writeMs', 'latencyMs'}
ISOLATED = '离线 核验 !'
SUMS = 'SHA256SUMS.txt'


def windows(text, encoding='ascii'):
    return (text.rstrip() + '\n').replace('\n', '\r\n').encode(encoding)


def launchers():
    data = {'README.txt': windows(Path(__file__).with_name('nacre-readme.txt').read_text('utf8'), 'utf-8-sig')}
    for name, options in {**PREVIEW, 'Photos': PHOTO + r' --capture "%~dp0Photographs"'}.items():
        if name != 'Photos':
            options += ' --loop --prepare-loop --workers 4 --no-capture %offline_test%'
        options += ' --shadow 2048 --prewarm'
        data[name + '.cmd'] = windows(r'''@echo off
setlocal DisableDelayedExpansion
set "offline_test="
if /I "%~1"=="--check" set "offline_test=--headless --frames 4"
"%~dp0player\studio.exe" ''' + options + r'''
set "rc=%errorlevel%"
if "%rc%"=="0" exit /b 0
echo Unable to run Nacre. See README.txt and player\README.txt.
if /I not "%~1"=="--check" pause
exit /b %rc%
''')
    return data


def manifest(path):
    return b.read_json(path.read_bytes())


def graph_for(player):
    graph = manifest(player / b.PROGRAM)
    seq = graph['sequence']
    times = [m['at'] for m in seq['markers'] if m.get('capture')]
    b.check(times == list(TIMES) and seq['shutter']['samples'] == 9 and graph['duration'] == 6.35,
            'Nacre timing changed. Update the wrapper and its notes before publication')
    b.check(graph['skeleton'].get('handDetail') == 'closeup'
            and all(graph['output'][k] for k in ('exr', 'dng', 'preview')), 'Missing hand detail or camera targets')
    return graph


def files(root):
    # Stable order matching Windows component-wise Path sorting, including on POSIX.
    def key(file):
        return tuple(p.casefold() for p in file.relative_to(root).parts)
    return sorted((p for p in root.rglob('*') if p.is_file()), key=key)


def inventory(root):
    return {p.relative_to(root).as_posix(): b.sha(p) for p in files(root)}


def sha_lines(mapping):
    return windows('\n'.join(f'{h}  {name}' for name, h in mapping.items()), 'utf8')


def verify_zip(path, folder):
    expected = {'Nacre/' + name: h for name, h in inventory(folder).items()}
    with zipfile.ZipFile(path) as z:
        b.check(len(z.infolist()) == len(expected) and set(z.namelist()) == expected.keys(),
                'Unexpected or duplicate outer archive entry')
        for info in z.infolist():
            name = b.checked_name(info.filename)
            b.check(info.orig_filename == name and info.file_size == (folder.parent / name).stat().st_size,
                    f'Bad name or size for {name}')
            with z.open(info) as f:
                b.check(b.digest(f) == expected[name], f'Archive differs at {name}')


def verify_release(release):
    folder = release / 'Nacre'
    player = folder / 'player'
    info = b.verify(player)
    graph = graph_for(player)
    b.check(info['program'] == b.PROGRAM and info['module'] == graph['shading']['module'],
            'Incorrect default performance')
    shader = manifest(player / 'authoring/.studio/pipelines' / info['module'] / 'manifest.json')
    b.check(shader['rendererABI'] >= 4 and not info['assets']['unrecognized'], 'Expected labelled Nacre assets')
    wrappers = launchers()
    for name, data in wrappers.items():
        b.check((folder / name).read_bytes() == data, f'Altered launcher or instructions: {name}')
    provided = inventory(folder)
    allowed = set(wrappers) | {'player/' + k for k in [b.MANIFEST, *info['files']]} | {SUMS}
    b.check(set(provided) == allowed, 'Unexpected contents in clean distribution')
    provided.pop(SUMS)
    b.check((folder / SUMS).read_bytes() == sha_lines(provided), 'Incorrect inner file digests')
    path = release / 'Nacre.zip'
    verify_zip(path, folder)
    fingerprint = b.sha(path)
    b.check((release / SUMS).read_bytes() == sha_lines({path.name: fingerprint}), 'Incorrect ZIP digest')
    return dict(zip=fingerprint, bytes=path.stat().st_size, files=len(allowed),
                ir=b.sha(player / info['program']), module=info['module'], abi=shader['rendererABI'],
                exe=b.sha(player / b.APP), assets=info['assets'], physx=(info['native'].get('physx') or {}).get('commit'),
                dynamic=len(manifest(player / b.pipeline(graph)[0] / 'templates.json')['entries']),
                native=sorted(manifest(player / 'spv/templates.json')['entries']))


def preserve(player, dest):
    """Keep a previously verified player intact across SDK lock changes."""
    info = b.verify(player)
    graph_for(player)
    for name in [b.MANIFEST, *info['files']]:
        target = b.local(dest, name)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(b.local(player, name), target)
    b.check(b.verify(dest) == info, 'Player changed during reassembly')


def package(root, binary=None, program=None, work=None, sdk=None, previous=None):
    dest = root / 'release'
    b.check(not os.path.lexists(dest), 'Refusing to replace an existing release')
    with tempfile.TemporaryDirectory(dir=root, prefix='.packing-') as temp:
        release = Path(temp) / 'release'
        folder = release / 'Nacre'
        if previous is not None:
            preserve(previous, folder / 'player')
        else:
            b.build(folder / 'player', program, binary, work, sdk)
        for name, data in launchers().items():
            (folder / name).write_bytes(data)
        (folder / SUMS).write_bytes(sha_lines(inventory(folder)))
        path = release / 'Nacre.zip'
        with zipfile.ZipFile(path, 'x') as z:
            for file in files(folder):
                entry = zipfile.ZipInfo(file.relative_to(release).as_posix(), date_time=(1980, 1, 1, 0, 0, 0))
                entry.create_system = 0
                entry.external_attr = 0x20
                entry.compress_type = zipfile.ZIP_DEFLATED
                with file.open('rb') as f, z.open(entry, 'w') as target:
                    shutil.copyfileobj(f, target, b.CHUNK)
        (release / SUMS).write_bytes(sha_lines({path.name: b.sha(path)}))
        report = verify_release(release)
        b.check(not os.path.lexists(dest), 'Release destination appeared during assembly')
        release.rename(dest)
    return report

def table(path):
    with path.open(encoding='utf-8-sig', newline='') as f:
        return list(csv.DictReader(f))


def journal(path):
    return [b.read_json(line) for line in path.read_bytes().splitlines()]


def photos(take):
    entries = journal(take / 'manifest.jsonl')
    b.check(len(entries) == len(TIMES), 'Expected five photographs')
    values, hashes = [], {}
    for i, (row, at) in enumerate(zip(entries, TIMES)):
        b.check(row['index'] == i and row['status'] == 'written'
                and abs(row['timeSeconds'] - at) < 1.e-10 and row['timing']['sampleSeconds'] == row['timeSeconds']
                and row['version'] & ((1 << 40) - 1) == row['frame'], 'Missing exposure or incorrect anchor')
        b.check(row['layers'] == 2 and row['eyes'] == ['left', 'right'] and row['depthMeters']
                and row['syntheticDng'] and row['width'] == 1920 and row['height'] == 1080
                and row['invalidDepth'] == row['nonFiniteSamples'] == 0, 'Incorrect photograph format')
        taps = row['shutter']['taps']
        b.check(row['shutter']['exposureIndex'] == i and len(taps) == 9
                and abs(sum(t['weight'] for t in taps) - 1.) < 1.e-10
                and taps[4]['frame'] == row['frame'] and taps[4]['version'] == row['version']
                and all(t['weight'] > 0. for t in taps)
                and all(u['seconds'] < v['seconds'] for u, v in zip(taps, taps[1:])), 'Incorrect exposure grid')
        folder = row['path']
        b.check(re.fullmatch(r'f[0-9]+_[0-9]+', folder) and len(row['files']) == len(FILES)
                and set(row['files']) == FILES, 'Unexpected photograph path')
        for name in FILES:
            path = b.local(take, folder + '/' + name)
            b.check(path.is_file() and path.stat().st_size > 0, 'Missing image')
            hashes[folder + '/' + name] = b.sha(path)
        # Disk timings depend on caching and scheduler decisions. Preserve every other field.
        values.append({k: v for k, v in row.items() if k not in COSTS})
    b.check(len(hashes) == len(TIMES)*len(FILES), 'Reused photograph folder')
    return values, hashes


def recording(folder):
    source = folder / 'display'
    data = inventory(source)
    expected = {f'f{i:06d}{suffix}.png' for i in range(84) for suffix in ('', '-right')}
    b.check(data.keys() == expected, 'Missing display photos')
    b.check(all(data[f'f{i:06d}.png'] != data[f'f{i:06d}-right.png'] for i in range(84)), 'Identical eye pair')
    views = table(folder / 'views.csv')
    b.check(len(views) == 84 and all(
        v['frame'] == v['presentation'] == str(i) and v['presented'] == '1'
        and v['width'] == '1920' and v['height'] == '1080' and abs(float(v['time_s']) - (1.3+i/60)) < 1.e-7
        for i, v in enumerate(views)), 'View times or dimensions changed')
    for name in ('events.jsonl', 'views.csv'):
        data[name] = b.sha(folder / name)
    return data


def cycle_length(graph):
    step = round(graph['duration']*60)
    b.check(step > 0 and step % 3 == 0 and abs(step-graph['duration']*60) < 1.e-8, 'Unexpected cycle length')
    return step


def cycles(folder, graph):
    metrics = table(folder / 'metrics.csv')
    actors = table(folder / 'actors.csv')
    step = cycle_length(graph)
    frames = 2*step+2
    b.check(len(metrics) == len(actors) == frames, 'Incomplete loop data')
    cuts = [i for i, row in enumerate(metrics) if float(row['loop_reset_ms']) > 0]
    b.check(cuts == [step, 2*step], 'Missing or shifted loop cut')
    for i, (row, pose) in enumerate(zip(metrics, actors)):
        b.check(int(row['frame']) == int(pose['frame']) == i and int(pose['epoch']) == i//step+1
                and int(row['version']) == ((int(pose['epoch']) << 40) | i)
                and row['tick'] == pose['tick'] and abs(float(row['time_s'])-(i%step)/60) < 1.e-6,
                'Pose, physics clock or epoch mismatch')
        if i >= step:
            b.check(all(pose[k] == actors[i-step][k] for k in pose if k not in ('epoch', 'frame')),
                    f'Actor drift at frame {i}')
    events = journal(folder / 'events.jsonl')
    def event_stream(epoch):
        return [{k: v for k, v in e.items() if k not in ('epoch', 'frame')} for e in events if e['epoch'] == epoch]
    first = event_stream(1)
    b.check(first == event_stream(2), 'Event replay changed')
    b.check([e['name'] for e in first if e['type'] == 'marker']
            == [m['name'] for m in graph['sequence']['markers']], 'Missing story markers')
    b.check(all(sum(e['type'] == k for e in first) == 1 for k in ('grab', 'release')), 'Missing physical gesture')
    witnesses = []
    for i in range(0, frames-step, step//3):
        for eye in ('', '-right'):
            def image_at(n):
                return b.sha(folder / 'display' / f'f{n:06d}{eye}.png')
            b.check(image_at(i) == image_at(i+step), f'Different cyclic image at {i} {eye}')
        witnesses.append([i, i+step])
    return dict(frames=frames, eventsPerCycle=len(first), cuts=cuts, stereoChecks=witnesses)


def audit(root):
    release = root / 'release'
    result = verify_release(release)
    test = root / ISOLATED
    relocated = test / 'Nacre'
    pristine = release / 'Nacre'
    graph = graph_for(pristine / 'player')
    b.check(b.verify(relocated / 'player') == b.verify(pristine / 'player'), 'Relocated player changed')
    for name, h in inventory(pristine).items():
        b.check(b.sha(b.local(relocated, name)) == h, f'Changed after playback: {name}')
    b.check(not any((test / '空白 工作目录').iterdir()), 'Preview wrote into its working directory')
    b.check(not (relocated / 'captures').exists(), 'Automatic captures in a preview')
    for key in ('Play', 'Stereo', 'Photos1', 'Photos2', 'reel', 'loop'):
        check_log(key, (test / (key + '.log')).read_text('utf8', errors='replace'), graph)
    original, = (root / 'plates1').glob('take-*')
    reference = photos(original)
    takes = sorted((relocated / 'Photographs').glob('take-*'))
    b.check(len(takes) == 2, 'Expected two independent runs of Photos.cmd')
    for take in takes:
        values, hashes = photos(take)
        b.check(values == reference[0], 'Clocks, sensor, seed or shutter changed')
        b.check(hashes == reference[1], 'Photo bytes changed')
    b.check(recording(root / 'screen1/hands') == recording(test / '双眼 近景'), 'Reel, camera or event changed')
    result.update(photos=len(reference[1]), repetitions=len(takes), seed=reference[0][0]['seed'], displayPairs=84,
                  loop=cycles(test / '循环 验证', graph), execution='same-machine headless')
    return result

def check_log(key, text, graph):
    b.check('Vulkan errors=0 warnings=0' in text and 'errors=0 warnings=0 sdk_' in text
            and 'dropped_events=0' in text and 'missing=0' in text, f'{key}: playback warnings or missing data')
    stages = sum(n['op'] == 'filter' for n in graph['nodes'])
    b.check('physics=direct' in text and f'filters={stages} ' in text, f'{key}: unexpected physics or graph')
    b.check(re.search(r'program=.*authoring[\\/]+studio\.ir\.json', text), f'{key}: default program was not loaded')
    if key.startswith('Photos'):
        b.check('photos submitted=5 written=5 dropped=0 failed=0 invalid=0 nonfinite=0' in text,
                f'{key}: incomplete photographic series')
    else:
        b.check('photos submitted=' not in text, f'{key}: unexpected camera activity')
    if key in PREVIEW:
        extent = PREVIEW[key].split('--size ')[1].split()[0]
        b.check(f'extent={extent}x2' in text and 'rendered=4 presented=4' in text,
                f'{key}: unexpected preview dimensions')


def exercise(root, binary, program):
    b.check(os.name == 'nt', 'Use a Windows host with Vulkan support for --exercise')
    release = root / 'release'
    verify_release(release)
    test = root / ISOLATED
    cwd = test / '空白 工作目录'
    cwd.mkdir(parents=True)
    with zipfile.ZipFile(release / 'Nacre.zip') as z:
        # Extract only a verified archive created from the requested trusted build.
        z.extractall(test)
    package_dir = test / 'Nacre'
    player = package_dir / 'player'
    graph = graph_for(player)
    b.check(inventory(package_dir) == inventory(release / 'Nacre'), 'Extraction differs from source')
    b.check(b.sha(player / b.APP) == b.sha(binary / b.APP) and b.sha(program) == b.sha(player / b.PROGRAM),
            'Player or performance rebuilt since package creation')
    env = isolated_environment()
    cmd = Path(env['SYSTEMROOT']) / 'System32/cmd.exe'

    def run(name, args, current):
        target = test / (name + '.log')
        with target.open('xb') as f:
            completed = subprocess.run(args, cwd=current, env=env, stdout=f, stderr=subprocess.STDOUT,
                                       creationflags=subprocess.CREATE_NO_WINDOW, timeout=180)
        b.check(completed.returncode == 0, f'Failed {name}. See {target}')
        print(name, 'completed', flush=True)

    def sequence(exe, dst, source=False):
        dst.mkdir(parents=True)
        args = [exe, *FILM.split(), '--sequence', dst / 'display', '--views', dst / 'views.csv',
                '--events', dst / 'events.jsonl', '--metrics', dst / 'metrics.csv']
        if source:
            args.extend(['--program', program])
        run('source-reel' if source else 'reel', args, ROOT if source else dst)

    sequence(binary / b.APP, root / 'screen1/hands', True)
    run('source-photos', [binary / b.APP, '--program', program, *PHOTO.split(), '--shadow', '2048',
                          '--prewarm', '--capture', root / 'plates1'], ROOT)
    for name in (*PREVIEW, 'Photos1', 'Photos2'):
        entry = 'Photos' if name.startswith('Photos') else name
        run(name, [cmd, '/d', '/v:off', '/c', 'call', package_dir / (entry + '.cmd'), '--check'], cwd)
    sequence(player / b.APP, test / '双眼 近景')
    spell = cycle_length(graph)
    loop = test / '循环 验证'
    loop.mkdir()
    run('loop', [player / b.APP, '--headless', '--loop', '--prepare-loop', '--fps', '60', '--rate', '120',
                 '--frames', str(2*spell+2), '--size', '1280x720', '--prewarm', '--workers', '4', '--shadow', '2048',
                 '--view', 'pair', '--sequence', 'display', '--every', str(spell//3), '--actors', 'actors.csv',
                 '--events', 'events.jsonl', '--metrics', 'metrics.csv', '--no-capture'], loop)
    return audit(root)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    which = p.add_mutually_exclusive_group(required=True)
    which.add_argument('--out', type=Path, help='New work directory. The player and ZIP go in its release/ folder')
    which.add_argument('--audit', type=Path, help='Check a prior --exercise folder without launching the player')
    p.add_argument('--exercise', action='store_true', help='Execute only a trusted matching local build')
    p.add_argument('--from-player', type=Path, help='Repackage a complete archived player without running it')
    p.add_argument('--program', type=Path)
    p.add_argument('--work', type=Path)
    p.add_argument('--bin', type=Path)
    p.add_argument('--sdk', type=Path)
    args = p.parse_args()
    if args.audit or args.from_player:
        if args.exercise or args.program or args.work or args.bin or args.sdk or (args.audit and args.from_player):
            p.error('Use --audit DIR alone or --out DIR --from-player PLAYER for a rebuild without execution')
    if args.audit:
        result = audit(args.audit.resolve(strict=True))
    else:
        root = args.out.absolute()
        root.mkdir(exist_ok=False, parents=True)
        if args.from_player:
            result = package(root, previous=args.from_player.resolve(strict=True))
        else:
            work = (args.work or Path(os.getenv('FRAME_WORK', ROOT.parent / 'engine-work'))).resolve()
            binary = (args.bin or work / 'build/studio/bin').resolve(strict=True)
            program = (args.program or ROOT / 'creation/filigree-hands.ir.json').resolve(strict=True)
            result = package(root, binary, program, work, args.sdk or b.sdk_for(binary))
            if args.exercise:
                result = exercise(root, binary, program)
        with (root / 'result.json').open('x', encoding='utf8') as f:
            json.dump(result, f, indent=2, ensure_ascii=False, allow_nan=False)
    print(json.dumps(result, ensure_ascii=False))


if __name__ == '__main__':
    main()
