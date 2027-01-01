"""Run trusted local players only. Uses Vulkan, never OpenXR or network services."""
import argparse
import csv
import json
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
import bundle as b


def telemetry(folder, graph, frames, size):
    def rows(name):
        with (folder / name).open(encoding='utf-8-sig', newline='') as stream:
            return list(csv.DictReader(stream))
    def vector(record, prefix):
        return tuple(float(record[f'{prefix}_{axis}']) for axis in 'xyz')

    cast = graph.get('cast', {})
    actors = rows('演员 姿态.csv')
    views = rows('实际 双眼.csv')
    visible = {item['frame']: item for item in views if item['presented'] == '1'}
    b.check(len(visible) == frames and [int(v['presentation']) for v in visible.values()] == list(range(frames)),
            'Non-contiguous display sequence')
    b.check(all(f"{v['width']}x{v['height']}" == size and (v['presented'] == '1') == bool(v['display_s'])
                and v['headset'] == '0' and not v['xr_predicted_ns'] for v in views), 'Wrong raster or clock')
    b.check(all(int(v['version']) == ((int(v['epoch']) << 40) | int(v['frame']))
                and all(math.isfinite(float(v[f'{s}_vp_{r}{c}']))
                        for s in ('left', 'right') for r in range(4) for c in range(4))
                for v in views), 'Invalid raster matrix or version')
    first, last = visible[next(iter(visible))], visible[next(reversed(visible))]
    b.check(float(last['time_s']) >= graph['duration'] - 1.e-6 and float(first['time_s']) == 0.,
            'Incomplete clip')
    names = {'$lead', *(role['name'] for role in cast.get('roles', []))}
    by_frame = {f:{} for f in visible}
    for row in actors:
        f, name = row['frame'], row['name']
        b.check(f in visible and name not in by_frame[f], 'Duplicate actor or unpresented pose')
        by_frame[f][name] = row
        v = visible[f]
        b.check(v['tick'] == row['tick'] and v['epoch'] == row['epoch'] and
                all(abs(float(v[k])-float(row[k])) < 1.e-5 for k in ('focus_m', 'convergence_m', 'animation_s')),
                'Actor pose is out of sync with the actual eye matrices')
    b.check(all(set(group) == names for group in by_frame.values()), 'Incomplete actor sample')
    report = dict(samples=len(views), displays=len(visible), poses=len(actors),
                  telemetry={k:b.sha(folder/k) for k in
                             ('实际 双眼.csv', '演员 姿态.csv', '三角 表面.csv', '输入 记录.jsonl')})
    events = [json.loads(line) for line in (folder / '交互 事件.jsonl').read_bytes().splitlines()]
    markers = [e['name'] for e in events if e['type'] == 'marker']
    b.check(markers == [m['name'] for m in graph.get('sequence',{}).get('markers',[])], 'Marker mismatch')
    report['markers'] = markers
    if names == {'$lead', 'traveller'} and 'sun' in markers:
        # In this clip both actors shift attention to the moving hand while
        # the lead's left hand is fully constrained against the other actor.
        errors, gaze = [], []
        for record in by_frame.values():
            lead, partner = record['$lead'], record['traveller']
            if float(lead['left_reach']) == 1:
                errors.append(1000*math.dist(vector(lead, 'left_goal'), vector(lead, 'left_palm')))
            if 3.17 < float(lead['animation_s']) < 3.56:
                for a, other, arm, height in ((lead, partner, 'right', .079), (partner, lead, 'left', .074)):
                    target = tuple(x + height*y for x,y in zip(vector(other, arm+'_palm'), vector(other, arm+'_fingers')))
                    gaze.append(1000*math.dist(target, vector(a, 'target')))
        b.check(errors and max(errors) < .01 and gaze and max(gaze) < .01, 'Constraint or gaze target not applied')
        report.update(reachFrames=len(errors), peakReachMm=max(errors), gazeTargets=len(gaze),
                      peakGazeTargetMm=max(gaze))
    return report


def isolated_environment():
    env = {k: v for k, v in os.environ.items()
           if not k.upper().startswith(('VK_', 'VULKAN_', 'XR_', 'VSCMD_', 'SDL_', 'PYTHON',
                                         'FRAME_WORK', 'NODE', 'NPM_', 'STUDIO_'))}
    win = env['SYSTEMROOT']
    env['PATH'] = os.pathsep.join([str(Path(win) / 'System32'), win])
    b.check(not shutil.which('node.exe', path=env['PATH']), 'Test PATH contains Node')
    return env


def run(exe, program, folder, frames, size, full=None):
    env = isolated_environment()
    folder.mkdir()
    stride = 10 if not full and frames >= 30 else 1
    args = [exe, '--headless', '--frames', str(frames), '--fps', '30', '--every', str(stride),
            '--size', size, '--shadow', '512', '--events', '交互 事件.jsonl',
            '--sequence', '双眼 双目', '--capture', '摄影 输出', '--exact', '--depth']
    if program:
        args.extend(['--program', program])
    if full:
        args.extend(['--views', '实际 双眼.csv', '--actors', '演员 姿态.csv',
                     '--mesh-audit', '三角 表面.csv', '--input-log', '输入 记录.jsonl'])
    result = subprocess.run(args, cwd=folder, env=env, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=90, check=False)
    (folder / 'playback.log').write_bytes(result.stdout)
    text = result.stdout.decode('utf-8', errors='replace')
    b.check(result.returncode == 0 and 'Vulkan errors=0 warnings=0 loader=0' in text, text[-1500:])
    b.check('dropped=0 failed=0 invalid=0 nonfinite=0' in text, 'Capture loss or error')
    filenames = {f'f{i:06}{suffix}.png' for i in range(0, frames, stride) for suffix in ('', '-right')}
    images = {p.name: b.sha(p) for p in (folder / '双眼 双目').glob('*.png')}
    b.check(set(images) == filenames, 'Missing eye or frame')
    b.check(images['f000000.png'] != images['f000000-right.png'], 'Both eyes unexpectedly identical')
    manifest, = (folder / '摄影 输出').glob('*/manifest.jsonl')
    photos = {}
    for line in manifest.read_text(encoding='utf-8').splitlines():
        j = json.loads(line)
        b.check(j['status'] == 'written' and j['layers'] == 2 and j['eyes'] == ['left', 'right']
                and j['depthMeters'], 'Capture has missing or incomplete stereo frame')
        for file in j['files']:
            photo = manifest.parent / b.checked_name(j['path']) / b.checked_name(file)
            photos[j['path'] + '/' + file] = b.sha(photo)
    b.check(any(x.endswith('linear.exr') for x in photos) and
            any(x.endswith('right.dng') for x in photos), 'Expected EXR + DNG assets')
    events = folder / '交互 事件.jsonl'
    filters = next((line for line in text.splitlines() if line.startswith('filters=')), '')
    return {'stereoPNG': images, 'photo': photos, 'device': text.splitlines()[0],
            **(telemetry(folder, full, frames, size) if full else {}),
            'filterReport': filters, 'extent': size,
            'eventsSHA256': b.sha(events), 'events': len(events.read_bytes().splitlines()),
            'physics': re.search(r'physics steps=.*', text)[0].rstrip().split(' sdk_submits=')[0]}


def one(folder, ir, binary, work, sdk, crt, frames, zip_mode, size, full=False):
    label = ir.name.split('.')[0]
    where = folder / label
    where.mkdir()
    target = where / ('剧目 归档.zip' if zip_mode else '直接 播放')
    start = time.perf_counter()
    info = b.build(target, ir, binary, work, sdk, crt)
    build_time = time.perf_counter() - start
    b.check(not info['assets']['unrecognized'], 'Unrecognized fixture material')
    if zip_mode:
        duplicate = where / '另一个 归档.zip'
        b.build(duplicate, ir, binary, work, sdk, crt)
        b.check(b.sha(duplicate) == b.sha(target), 'Non-reproducible ZIP')
        player = where / '异地 放映 🎬'
        # Extract only the archive we just produced and verified.
        with zipfile.ZipFile(target) as z:
            z.extractall(player)
    else:
        player = target
    b.check(info == b.verify(player), 'Inventory changed after relocation')
    packaged = set(info['files'])
    b.check(not any(x.lower().endswith(('.pdb', '.ts', '.cpp', '.slang', '.obj', '.lib', '.ilk', '.exp'))
                    or x.endswith('.exe') and x != b.APP for x in packaged), 'Unexpected development data')
    if label == 'meeting':
        b.check(info['module'] and len(info['assets']['files']) == 4, 'Missing second actor or cold pipeline')
        b.check(len(list((player / 'spv/.studio/renderer').glob('*.spv'))) == 1, 'Redundant built-in pipeline')
    if label == 'locomotion-library':
        b.check('authoring/assets/characters/gestures.gltf' in packaged, 'Motion source missing')
    graph = json.loads(ir.read_bytes())
    builtins = json.loads((player / 'spv/templates.json').read_bytes())['entries'] if not b.compute_only(graph) else {}
    b.check(('skinPressure' in builtins) == ('skinPressure' in b.native_stages(graph)),
            'Incorrect native pressure shader selection')
    if full:
        frames = math.ceil(graph['duration']*30)+1
    original = run(binary / b.APP, ir, where / '原工程 工作区', frames, size, graph if full else None)
    relocated = run(player / b.APP, None, where / '独立 工作区 🎥', frames, size, graph if full else None)
    stages = graph.get('shading', {}).get('filters', {})
    if stages:
        shaders = json.loads((player / b.pipeline(graph)[0] / 'templates.json').read_bytes())['entries']
        entries = {name for name in shaders if name.startswith('filter_')}
        b.check(entries == {'filter_' + name for name in stages}, 'Missing or redundant dynamic stages')
        passes = [node for node in graph['nodes'] if node['op'] == 'filter']
        if passes:
            b.check(relocated['filterReport'].startswith(f'filters={len(passes)} '),
                    'Player did not report the expected filter passes')
    if label == 'relay':
        b.check(re.search(r'grabs=[1-9]\d* releases=[1-9]\d*', relocated['physics']),
                'Expected real grab and release transitions')
    for key in original:
        b.check(original[key] == relocated[key], f'Original and relocated {key} differ, see {where}')
    b.check(info == b.verify(player), 'Playback modified the package')
    return {'name': label, 'payloadBytes': sum(x['bytes'] for x in info['files'].values()),
            'payloadFiles': len(info['files']), 'buildSeconds': round(build_time, 3),
            'zipBytes': target.stat().st_size if zip_mode else None,
            'zipSHA256': b.sha(target) if zip_mode else None,
            'playerSHA256': info['files'][b.APP]['sha256'], 'module': info['module'],
            'physx': (info['native'].get('physx') or {}).get('commit'), 'external': info['native']['external'],
            'referenceEqual': True, **relocated}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--out', type=Path, help='Keep the archives, outputs and logs in a new folder')
    p.add_argument('--work', type=Path, default=Path(os.getenv('FRAME_WORK', ROOT.parent / 'engine-work')))
    p.add_argument('--bin', type=Path)
    p.add_argument('--sdk', type=Path)
    p.add_argument('--crt', type=Path)
    p.add_argument('--program', type=Path, help='Test one alternative EXR+DNG fixture as a ZIP')
    p.add_argument('--full', action='store_true', help='Run through the end and compare every pose, view and stereo PNG')
    p.add_argument('--size', default='320x192', help='Per-eye output dimensions')
    args = p.parse_args()
    work = args.work.resolve()
    binary = (args.bin or work / 'build/studio/bin').resolve()
    sdk = args.sdk or b.sdk_for(binary)
    scratch = work / 'bundle'
    scratch.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=scratch) as temp:
        folder = (args.out or Path(temp) / '试播').absolute()
        folder.mkdir(parents=True, exist_ok=False)
        results = []
        fixtures = [('creation/meeting.ir.json', 3, True),
                    ('creation/relay.ir.json', 121, False),
                    ('authoring/examples/locomotion-library.ir.json', 3, False)]
        if args.program:
            fixtures = [(args.program.resolve(), 121 if args.program.name == 'relay.ir.json' else 3, True)]
        for name, frames, zipped in fixtures:
            report = one(folder, ROOT / name, binary, work, sdk, args.crt, frames, zipped, args.size, args.full)
            results.append(report)
            print(f"{name} {report['payloadBytes']} payload bytes, "
                  f"{len(report['stereoPNG'])} PNGs and {len(report['photo'])} camera files identical")
        (folder / 'report.json').write_text(json.dumps(results, indent=2) + '\n', encoding='utf-8')


if __name__ == '__main__':
    main()
