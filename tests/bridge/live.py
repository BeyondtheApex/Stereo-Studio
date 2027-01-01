"""Exercise identical direct and ECS fronts with a real solver and optional consumers."""
import argparse
import copy
import json
import os
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent/'gpu'))
import paired

MODES = ('direct', 'ecs', 'outputs')


def build(node, root):
    root.mkdir(exist_ok=True, parents=True)
    program = HERE.parents[1]/'authoring/build.mjs'
    for name in ('LiveWorld', 'Live'):
        path = root/(name+'.ir.json')
        source = HERE/(name+'.ts')
        options = ['--runtime', source] if name == 'LiveWorld' else ['--renderer', source, '--shaders', HERE/'live.json']
        subprocess.run([node, program, *options, '--out', path], cwd=root, check=True, timeout=80)
    plan = json.loads((root/'Live.ir.json').read_text(encoding='utf8'))
    units = plan['pipelines']
    seed = units.pop()
    paired.require(seed['name'] == 'seed' and units[0]['name'] == 'front', 'Wrong test composition')
    paired.dump(root/'Seed.ir.json', seed['graph'])
    for outputs in (False, True):
        cfg = copy.deepcopy(plan)
        if not outputs:
            cfg['pipelines'] = cfg['pipelines'][:1]
        base = 'Multi' if outputs else 'Single'
        paired.dump(root/(base+'.ir.json'), cfg)
        for u in cfg['pipelines']:
            if u['name'] in ('front', 'monitor', 'finder'):
                ports = u['graph']['outputs']
                ports.extend(dict(p, name=p['name']+'Test', readback=True) for p in list(ports))
        paired.dump(root/(base+'Test.ir.json'), cfg)
    for name in ['Seed', 'Single', 'Multi', 'MultiTest', 'SingleTest']:
        subprocess.run([node, program, '--renderer', '--verify', root/(name+'.ir.json')], cwd=root, check=True, timeout=55)
    paired.dump(root/'fingerprints.json', {f.relative_to(root).as_posix():paired.digest(f)
                for f in sorted(root.rglob('*')) if f.suffix == '.spv' or f.name.endswith('.ir.json')})


def execute(exe, module, root, out, mode, kind, warm, frames):
    args = [exe, root, module, mode, kind, str(warm), str(frames)]
    text = paired.execute(args, out, kind)
    paired.require(text, 'Missing device')
    rows = paired.samples(out, warm, frames)
    report = json.loads((out/'report.json').read_text(encoding='utf8'))
    paired.require(report['mode'] == mode and report['frames'] == warm + frames and
                   report['ticks'] == (warm + frames)*4//3 and report['worldSteps'] == report['ticks'],
                   'Clock mismatch', out)
    return rows, report


def verify(exe, module, root, out):
    results = {}
    for mode in MODES:
        rows, report = execute(exe, module, root, out/mode, mode, 'verify', 0, 18)
        results[mode] = report
        print(mode, {k:v for k,v in report.items() if k not in ("color", "depth", "poses")})
    for key in ['color', 'depth', 'poses', 'ticks', 'tableBytes', 'tileRanges', 'boundBytes']:
        paired.require(all(r[key] == results['direct'][key] for r in results.values()), 'Different fronts', key)
    paired.require(results['outputs']['photos'] == 1 and results['outputs']['monitor'] == 18 and
                   results['outputs']['finder'] == 3 and results['outputs']['meter'] == 6, 'Consumer cadence')
    paired.dump(out/'verified.json', results)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    for key in ('node', 'exe', 'module', 'out'):
        p.add_argument('--'+key, required=True, type=Path)
    args = p.parse_args()
    out = args.out.resolve()
    root = out/'programs'
    build(args.node.resolve(), root)
    verify(args.exe.resolve(), args.module.resolve(), root, out/'validation')
