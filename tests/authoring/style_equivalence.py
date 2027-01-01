"""Compare authored revisions, optionally using their respective frozen players."""
from __future__ import annotations

import argparse
import csv
import hashlib
import json
import subprocess
from pathlib import Path

CASES = {
    'creation': ('afterlight', 'answer', 'filigree-focus', 'filigree-hands', 'filigree-skin',
                 'filigree', 'meeting', 'orrery', 'soft-light', 'sundial', 'tidelight'),
    'tests/authoring': ('shading', 'filters', 'contact-pair', 'hand-mask', 'horizon'),
    'tests/capture': ('HandsProbe', 'LensChart', 'LensPupil', 'Optics', 'OpticsPattern', 'SkinAtlas', 'SkinProbe'),
}
ROOT = Path(__file__).resolve().parents[2]


def require(condition, message):
    if not condition:
        raise ValueError(message)


def hash_file(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def program(file, expected, *, archived=False):
    ir = json.loads(file.read_bytes())
    shading = ir['shading']
    name = shading.pop('module')
    require(set(shading) <= {'version', 'params', 'filters'}, f'Unexpected runtime data in {file}')
    folder = file.parent / '.studio/pipelines' / name
    manifest = json.loads((folder / 'manifest.json').read_bytes())
    require(manifest['module'] == name and manifest.get('filters') == shading.get('filters'), f'Bad module {name}')
    require(manifest['contract'] == [[p['name'], p['width']] for p in shading['params']], f'Bad parameters {name}')
    if archived and manifest['version'] == 1:
        # Historical references are read only by this comparison tool. The new
        # player has no alias-based SPIR-V lookup or old descriptor layout.
        hashes = manifest['hashes']
        expected = expected - {'shadowDepth'}
        def binary(name, key):
            return folder / (name + '.spv')
    else:
        templates = folder / 'templates.json'
        require(manifest['version'] == 2 and hash_file(templates) == manifest['templates'], f'Bad templates {name}')
        entries = json.loads(templates.read_bytes())['entries']
        hashes = {alias: entry['module'] for alias, entry in entries.items()}
        store = folder / '.studio/renderer'
        require({f.name for f in store.iterdir()} == {k+'.spv' for k in hashes.values()}, f'Stale module {name}')
        require(not list(folder.glob('*.spv')), f'Unexpected flat SPIR-V {name}')
        def binary(alias, key):
            return store / (key + '.spv')
    require(set(hashes) == expected | {'filter_' + k for k in shading.get('filters', {})}, f'Bad entries {name}')
    for entry, digest in hashes.items():
        require(hash_file(binary(entry,digest)) == digest, f'Damaged {entry} in {name}')
    return ir, name, hashes


def render(exe, file, where, frames, size, start):
    where.mkdir(parents=True)
    cmd = [str(exe), '--headless', '--validate', '--size', size, '--fps', '90', '--rate', '120',
           '--frames', str(frames), '--time', str(start), '--program', str(file), '--sequence', str(where / 'eyes'),
           '--metrics', str(where / 'frames.csv'), '--exact', '--capture', str(where / 'photos'), '--photo-every', '1',
           '--depth']
    result = subprocess.run(cmd, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=180)
    log = where / 'player.log'
    log.write_bytes(result.stdout)
    require(not result.returncode and b'Vulkan errors=0 warnings=0' in result.stdout, f'Player failure, see {log}')
    require(f'photos submitted={frames} written={frames} dropped=0 failed=0'.encode() in result.stdout,
            f'Missing photo, see {log}')
    images = {p.name: hash_file(p) for p in sorted((where/'eyes').glob('*.png'))}
    photos = sorted((where/'photos').glob('take-*/f*/linear.exr'))
    require(len(images) == 2*frames and len(photos) == frames, f'Incomplete images {file}')
    with (where/'frames.csv').open(newline='') as fp:
        values = [{k: v for k, v in row.items() if not k.endswith(('_ms', '_ns'))}
                  for row in csv.DictReader(fp)]
    require(sum(int(row['presented']) for row in values) == frames, f'Incomplete timeline {file}')
    return values, images, photos


def compare_exr(a, b):
    import OpenEXR
    import numpy as np
    changed = channels = 0
    peak = 0.
    for old, new in zip(a, b, strict=True):
        with OpenEXR.File(str(old), separate_channels=True) as x, OpenEXR.File(str(new), separate_channels=True) as y:
            require(len(x.parts) == len(y.parts) == 2, f'Expected two eyes {new}')
            for u, v in zip(x.parts, y.parts, strict=True):
                require(set(u.channels) == set(v.channels) >= {'R', 'G', 'B', 'Z'}, f'Bad EXR channels {new}')
                for channel, entry in u.channels.items():
                    p, q = entry.pixels, v.channels[channel].pixels
                    require(p.shape == q.shape and p.dtype == q.dtype and np.isfinite(p).all()
                            and np.isfinite(q).all(), f'Invalid EXR data {new}')
                    channels += p.size
                    delta = int(np.count_nonzero(p != q))
                    if delta:
                        changed += delta
                        peak = max(peak, float(np.max(np.abs(p.astype(float)-q))))
    return dict(samples=channels, changed=changed, maximum=peak)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--bake', type=Path, help='Compile a source checkout to a new --out directory')
    parser.add_argument('--baseline', type=Path)
    parser.add_argument('--candidate', type=Path)
    parser.add_argument('--studio', type=Path, help='When provided, also compare real stereo captures')
    parser.add_argument('--baseline-studio', type=Path, help='Frozen player for historical references')
    parser.add_argument('--frames', type=int, default=3)
    parser.add_argument('--size', default='375x213')
    parser.add_argument('--start', type=float, default=1.85)
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    require(1 <= args.frames <= 300, 'Expected 1..300 samples')
    out.mkdir(parents=True)
    cases = [Path(family)/name for family, names in CASES.items() for name in names]
    if args.bake:
        for path in cases:
            subprocess.run(['node', 'authoring/build.mjs', path.with_suffix('.ts'), '--out',
                            (out/path).with_suffix('.ir.json')], cwd=args.bake.resolve(), timeout=180, check=True)
        return
    require(args.baseline and args.candidate, 'Need either --bake or both compiled trees')
    expected = set(json.loads((ROOT/'shaders/entries.json').read_bytes()))
    records = {}
    report = dict(size=args.size, frames=args.frames, start=args.start, cases=records)
    exe = args.studio.resolve() if args.studio else None
    baseline = args.baseline_studio.resolve() if args.baseline_studio else exe
    if exe:
        report.update(player=str(exe), sha256=hash_file(exe),
                      baselinePlayer=str(baseline), baselineSha256=hash_file(baseline))
    matches = True
    for path in cases:
        left, right = [(p.resolve()/path).with_suffix('.ir.json') for p in (args.baseline,args.candidate)]
        a, before, old = program(left, expected, archived=True)
        b, after, new = program(right, expected)
        require(a == b and old.keys() <= new.keys(), f'Program changed outside shader module {path}')
        row = dict(before=before, after=after, stages=len(new), added=sorted(new.keys()-old.keys()),
                   changed=sorted(k for k in old if new[k] != old[k]))
        records[path.as_posix()] = row
        if exe:
            x, y = [render(player,file,out/path/key,args.frames,args.size,args.start)
                    for key,file,player in [('old',left,baseline),('new',right,exe)]]
            row.update(stateEqual=x[0] == y[0], eyes=len(x[1]), eyeChanges=sum(x[1][k]!=y[1].get(k) for k in x[1]),
                       exr=compare_exr(x[2],y[2]))
            matches &= row['stateEqual'] and not row['eyeChanges'] and not row['exr']['changed']
        print(path, {k: v for k,v in row.items() if k not in ('before','after')}, flush=True)
        (out/'report.json').write_text(json.dumps(report,indent=2)+'\n','utf8')
    require(matches,'Visual/state difference detected, see '+str(out/'report.json'))


if __name__ == '__main__':
    main()
