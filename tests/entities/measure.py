"""Profile cold scene registration and independently verify dense cast playback."""
import argparse
import json
import math
from pathlib import Path
import statistics
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import workloads


def percentile(values, ratio):
    return sorted(values)[math.ceil(ratio * len(values)) - 1]


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('check', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--inputs', required=True, type=Path)
    parser.add_argument('--samples', default=512, type=int)
    parser.add_argument('--rounds', default=5, type=int)
    parser.add_argument('--cases', nargs='+')
    args = parser.parse_args()
    source, check, output = args.inputs.resolve(), args.check.resolve(), args.output.resolve()
    workloads.require(args.rounds > 0 and 8 <= args.samples <= 32768, 'invalid sample count')
    workloads.require(not output.is_relative_to(source), 'immutable workload')
    manifest = workloads.validate(source)
    selected = args.cases or list(manifest['cases'])
    workloads.require(set(selected) <= set(manifest['cases']) and len(set(selected)) == len(selected),
                      'unknown or duplicate workload')
    output.mkdir(parents=True)
    report = {'exe': workloads.sha(check), 'manifest': workloads.sha(source / 'workload.json'),
              'samples': args.samples, 'rounds': args.rounds, 'runs': []}
    for iteration in range(args.rounds):
        for case in selected[::1 if not iteration % 2 else -1]:
            path = source / manifest['cases'][case]['path']
            command = [str(check), str(path), str(args.samples)]
            result = subprocess.run(command, cwd=ROOT, timeout=180, capture_output=True, encoding='utf8')
            prefix = output / f'{iteration:02}-{case}'
            prefix.with_suffix('.txt').write_text(result.stdout + result.stderr, encoding='utf8')
            result.check_returncode()
            record = json.loads(result.stdout.splitlines()[-1])
            workloads.require(record['samples'] == args.samples, 'wrong sample count')
            for key, values in record.items():
                if key.endswith('_us'):
                    workloads.require(len(values) == args.samples and
                                      all(math.isfinite(x) and x >= 0 for x in values), f'invalid {key}')
            delta = [b - a for a, b in zip(record['world_us'], record['world_and_bind_us'], strict=True)]
            if "files_once_us" in record:
                record["file_delta_us"] = [b - a for a, b in zip(record["files_per_role_us"],
                                                                 record["files_once_us"], strict=True)]
            row = {'case': case, 'command': command, 'iteration': iteration, 'input': workloads.sha(path),
                   'objects': record['objects'], 'actors': record['actors'], 'pose_digest': record['pose_digest']}
            for key, values in (record | {'paired_us': delta}).items():
                if key.endswith('_us'):
                    row[key] = {'p50': statistics.median(values), 'p95': percentile(values, .95)}
            report['runs'].append(row)
            print(iteration, case, row['bind_us'], 'PASS', flush=True)
    workloads.require(report['exe'] == workloads.sha(check), 'binary changed during measurement')
    workloads.require(manifest == workloads.validate(source), 'inputs modified')
    summary = {}
    for case in selected:
        runs = [r for r in report['runs'] if r['case'] == case]
        workloads.require(len({r['pose_digest'] for r in runs}) == 1, f'non-reproducible {case} poses')
        summary[case] = {key: {p: statistics.median(r[key][p] for r in runs) for p in ('p50', 'p95')}
                         for key in runs[0] if key.endswith('_us')}
    report['median_of_runs'] = summary
    (output / 'summary.json').write_text(json.dumps(report, indent=2), encoding='utf8')


if __name__ == '__main__':
    run()
