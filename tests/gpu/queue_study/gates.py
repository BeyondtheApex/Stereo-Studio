"""Exercise current or archived activation builds with the SDK producer queue held."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess

from trace_metrics import require


def fields(lines, prefix):
    row, = [line for line in lines if line.startswith(prefix)]
    return dict(re.findall(r'(\w+)=([0-9.]+)', row))


def check(log, route, mixed, mainline=False):
    lines = log.read_text(encoding='utf8', errors='replace').splitlines()
    mode='--stall-'+route+('_mixed' if mixed else '') if mainline else '--live'
    require(any(line.startswith('PASS activation mode='+mode+' ') for line in lines), 'Missing exit proof', log)
    require(not any('VUID-' in line or 'SYNC-HAZARD-' in line for line in lines), 'Validation error', log)
    info = fields(lines, 'device=') if mainline else fields(lines, 'queue_families ')
    gate = fields(lines, 'solver_gate ')
    recovery = fields(lines, 'realtime_draws=')
    split = route in ('split', 'compute', 'peer')
    cross = route in ('family', 'compute')
    require(int(gate['retained_tick']) == 3 and int(gate['queued_sdk_calls']) > 0, 'Invalid gate', log)
    require(bool(int(gate['split'])) == split, 'Wrong queue mode', log)
    if mainline:
        require(fields(lines, 'shutdown_ms=')['released_before_gpu']=='1',
                'Shutdown waited for the blocked reader',log)
        require(info['graphics_family']==gate['producer_family'] and info['validation']=='1'
                and int(gate['mixed'])==int(mixed), 'Unexpected device or profile', log)
        if split:
            q = fields(lines, 'gpu_producer ')
            require(q['family']==info['graphics_family'] and q['separate']=='1' and int(q['available'])>=2,
                    'No independent queue', log)
    else:
        require(bool(int(info['concurrent'])) == cross, 'Wrong sharing strategy', log)
        require((info['graphics'] != gate['producer_family']) == (route == 'compute'),
                'Wrong producer family', log)
    complete, attempts = int(gate['old_completed']), int(gate['attempted'])
    require(0 < attempts <= 8 and 0 <= complete <= attempts and (not split or complete == attempts == 8),
            'No display progress during an independent producer wait', log)
    if mainline:
        frames=[dict(re.findall(r'(\w+)=([^ ]+)',line)) for line in lines if line.startswith('solver_frame ')]
        require(len(frames)==attempts and all(int(r["tick"])==3 for r in frames) and
                len({int(r['sequence']) for r in frames})==1 and
                [int(r["frame"]) for r in frames]==list(range(2,2+attempts)),
                "Invalid retained samples",log)
        require(all(r['pending']==str(int(split)) for r in frames) and complete==(8 if split else 0)
                and int(gate['display_ahead'])==int(split), "Wrong gate status",log)
        submissions=[dict(re.findall(r'(\w+)=([^ ]+)',line)) for line in lines if line.startswith("gpu_submit ")]
        draws={int(v["point"]):v for v in submissions if v.get('source')=='render'}
        require(len(draws)==int(recovery["retired"])==sum(s.get('source')=='render' for s in submissions)
                and all(draw["result"]=="0" and draw["family"]==info["graphics_family"]
                        for draw in draws.values()), "Wrong render count or completion",log)
        for f in frames:
            draw=draws[int(f["point"])]
            require(int(draw["version"])==(1<<40)+int(f["frame"]) and draw["result"]=="0"
                    and int(draw["waits"])==int(split), "Stale frame or producer dependency",log)
    require(int(gate['bytes']) > 0 and int(recovery['retired']) == attempts + 15,
            'Missing snapshot or retired frame', log)
    require(int(recovery['reset_reload']) == 1 and int(recovery['blocked_frames']) == 8 + complete,
            'Missing epoch or delayed publication recovery', log)
    return {**gate, **recovery, 'route':route, 'mixed':mixed}


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('work', type=Path)
    cli.add_argument('--tag', default='gated')
    cli.add_argument('--pairs', type=int, default=2)
    cli.add_argument('--replay', action='store_true')
    cli.add_argument('--mainline',type=Path,help='Test a current application bin directory without isolated queue patches')
    args = cli.parse_args()
    require(re.fullmatch('[a-zA-Z0-9_-]+', args.tag) and args.pairs > 0, 'Invalid run name or repetitions')
    work = args.work.resolve()
    folder = args.mainline.resolve() if args.mainline else work/'assembly/bin'
    exe = folder/'studio_activation_check.exe'
    output = work/args.tag
    if not args.replay:
        output.mkdir()
    def image():
        files = [exe, *folder.glob('*.dll')]
        for name in ('spv','authoring','assets','shaders'):
            files.extend(f for f in (folder/name).rglob('*') if f.is_file())
        return {file.relative_to(folder).as_posix():hashlib.sha256(file.read_bytes()).hexdigest()
                for file in sorted(files)}
    binary = image() if args.mainline else None
    records = []
    routes = ('shared','peer') if args.mainline else ('shared','split','family','compute')
    order = [(r, mixed) for r in routes for mixed in (False, True)]
    for i in range(args.pairs):
        for route, mixed in order[::(-1)**i]:
            log = output/f'{i}-{route}-{int(mixed)}.log'
            if not args.replay:
                env = dict(os.environ, VK_LAYER_VALIDATE_SYNC='1', STUDIO_SUBMISSION_TRACE='1',
                           STUDIO_QUEUE_STUDY=route)
                for name in ['STUDIO_QUEUE_OBSERVER', 'STUDIO_GATE_MIXED']:
                    env.pop(name, None)
                if mixed:
                    env['STUDIO_GATE_MIXED'] = '1'
                mode='--live'
                if args.mainline:
                    env.pop("STUDIO_QUEUE_STUDY",None)
                    env.pop("STUDIO_GATE_MIXED",None)
                    mode='--stall-'+route+('_mixed' if mixed else '')
                with log.open('wb') as stream:
                    subprocess.run([exe, folder, mode], env=env, stdout=stream,
                                   stderr=subprocess.STDOUT, timeout=40, check=True)
            row = check(log, route, mixed, bool(args.mainline))
            if args.mainline:
                row['digest']=hashlib.sha256(log.read_bytes()).hexdigest()
            print(log.name, row['old_completed'], 'of', row['attempted'], 'during gate',
                  row['bytes'], 'bytes', row['duration_ms'], 'ms', flush=True)
            records.append(row)
    sizes = [{r['bytes'] for r in records if r['mixed'] == mixed} for mixed in (False, True)]
    require(all(len(s) == 1 for s in sizes) and int(min(sizes[1])) > int(min(sizes[0])),
            'Physical byte count changed across the routes')
    summary = dict(exe=hashlib.sha256(exe.read_bytes()).hexdigest(), records=records)
    if args.mainline:
        require(binary == image(), 'Test image changed')
        summary['files'] = binary
    path = output/'proof.json'
    if args.replay:
        require(json.loads(path.read_text(encoding='utf8')) == summary, 'Activation evidence changed')
    else:
        path.write_text(json.dumps(summary, indent=2), encoding='utf8')


if __name__ == '__main__':
    main()
