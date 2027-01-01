"""Check complete headless playback under serial and normal CPU graph dispatch.

Run from a configured engine environment. No timestamp thresholds are inferred
from functional runs. The durable evidence directory must be new.
"""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import workloads


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def play(folder, tag, exe, workers, program, options, frames, settings, size):
    prefix = folder / tag
    def path(suffix):
        return Path(str(prefix) + suffix)
    argv = [str(exe), '--headless', '--validate', '--fps', str(settings['fps']), '--rate', str(settings['rate']),
            '--size', size, '--prewarm', '--frames', str(frames), '--program', str(program),
            '--workers', str(workers), '--metrics', str(path('.csv')),
            '--actors', str(path('-actors.csv')), '--probes', str(path('-probes.csv')),
            '--views', str(path('-views.csv')), '--events', str(path('-events.jsonl')), '--shot', str(path('.png')), *options]
    if workers:
        argv.append('--parallel-frame')
    with path('.log').open('wb') as log:
        subprocess.run(argv, stdout=log, stderr=subprocess.STDOUT, timeout=180, check=True, cwd=ROOT)
    log = path('.log').read_text(encoding='utf-8', errors='replace')
    if 'Vulkan errors=0 warnings=0' not in log or 'errors=0 warnings=0 sdk_submits=' not in log:
        raise RuntimeError(f'Unexpected diagnostics in {path(".log")}')
    with path('.csv').open(encoding='utf-8', newline='') as stream:
        samples = list(csv.DictReader(stream))
    if len(samples) != frames:
        raise ValueError(f'Expected {frames} frames, got {len(samples)}')
    state = [{k: v for k, v in row.items() if not k.endswith(('_ms', '_ns'))} for row in samples]
    hashes = {name: digest(path(name)) for name in
              ('-actors.csv', '-events.jsonl', '-probes.csv', '-views.csv', '.png', '-right.png')}
    hashes['state'] = hashlib.sha256(json.dumps(state, sort_keys=True).encode('utf-8')).hexdigest()
    return {'binary': digest(exe), 'argv': argv, 'frames': len(state), 'checks': hashes}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('player', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--baseline', type=Path)
    parser.add_argument('--inputs', type=Path, required=True, help="prepared by tools/workloads.py")
    parser.add_argument('--frames', type=int, help="default is the full workload")
    parser.add_argument('--size', help="default is the full workload resolution, use only for a smoke check")
    parser.add_argument('--workers', type=int, default=4)
    parser.add_argument('--cases', nargs='+')
    args = parser.parse_args()
    if (args.frames is not None and args.frames < 1) or not 1 <= args.workers <= 32:
        parser.error('frames must be positive and workers must be in [1,32]')
    runs = [('serial', args.player.resolve(), 0), ('parallel', args.player.resolve(), args.workers)]
    if args.baseline:
        runs.append(('baseline', args.baseline.resolve(), 0))
    inputs = args.inputs.resolve()
    manifest = workloads.validate(inputs)
    settings = manifest['settings']
    size = args.size or settings['size']
    selected = args.cases or list(manifest['cases'])
    if not set(selected) <= set(manifest['cases']) or len(set(selected)) != len(selected):
        parser.error("unknown or repeated cases")
    root = args.output.resolve()
    if root.is_relative_to(inputs):
        parser.error("inputs must remain read-only")
    root.mkdir(parents=True)
    failures = []
    for case in selected:
        spec = manifest['cases'][case]
        frames = args.frames or spec['frames']
        program = inputs / spec['path']
        options = spec['flags']
        folder = root / case
        folder.mkdir()
        results = {tag: play(folder, tag, exe, workers, program, options, frames, settings, size)
                   for tag, exe, workers in runs}
        results['program_hash'] = digest(program)
        results['input_digest'] = workloads.identity(manifest)
        results['smoke'] = (frames != spec['frames'] or size != settings['size'])
        for tag, _, _ in runs[1:]:
            for key, value in results['serial']['checks'].items():
                if results[tag]['checks'][key] != value:
                    failures.append((case, tag, key))
        (folder / 'comparison.json').write_text(json.dumps(results, indent=2), encoding='utf-8')
        issues = [failure for failure in failures if failure[0] == case]
        print(case, 'FAIL' if issues else 'PASS', issues, flush=True)
    if workloads.validate(inputs) != manifest:
        raise RuntimeError("inputs changed")
    if failures:
        raise SystemExit(1)


if __name__ == '__main__':
    main()
