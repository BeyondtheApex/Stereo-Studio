"""Run the shipped program entry point on hidden WSI and private XR images."""
import csv
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

node, exe, folder, manifest = sys.argv[1:]
src = Path(__file__).resolve().parent
out = Path(folder).resolve()
out.mkdir(parents=True, exist_ok=True)
sys.path.insert(0, str(src.parents[1]/'xr'))
from mock_run import test_environment

package = out/'WindowProgram.ir.json'
subprocess.run([node, src.parents[2]/'authoring/build.mjs', '--renderer', src/'WindowProgram.ts',
                '--shaders', src/'surface.json', '--out', package], cwd=out, check=True, timeout=70)


def run(case, window, xr):
    n = 3 if xr else 9
    with TemporaryDirectory(dir=out) as tmp:
        work = Path(tmp)
        env = test_environment(Path(manifest), work, no_haptics=True)
        stats = out/(case+'.csv')
        args = [exe, '--program', package, '--frames', str(n), '--fps', '90', '--time', '.25',
                '--metrics', stats, '--profile', '--validate']
        args += ['--window', '320x180', '--no-vsync'] if window else ['--headless']
        if xr:
            args.append('--xr')
            env['STUDIO_TEST_XR_UNORM'] = '1'
            env['STUDIO_TEST_XR_RELEASED'] = str(work/'released.rgba')
        p = subprocess.run(args, cwd=work, env=env, timeout=50,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
        print(case, p.stdout)
        assert not p.returncode and 'Vulkan errors=0 warnings=0' in p.stdout
        assert f'renderer frames={n} programs=3 submissions={n*3}' in p.stdout and 'physics steps=' not in p.stdout
        closed = [json.loads(line.split(' ', 1)[1]) for line in p.stdout.splitlines() if line.startswith('host_closed ')]
        assert len(closed) == int(window)
        if window:
            w, = closed
            assert w['hidden'] and not w['vsync'] and w['submitted'] == w['presented'] == n
            assert w['extent'] == w['requested'] == [320, 180]
        if xr:
            events = [json.loads(line) for line in (work/'device.jsonl').read_text().splitlines()]
            assert [e['frame'] for e in events if e['type'] == 'frame'] == list(range(1, n+1))
            eyes = b''.join(bytes(c)*(160*96) for c in [(0,255,0,255), (255,0,0,255)])
            assert (work/'released.rgba').read_bytes() == eyes*n
        rows = list(csv.DictReader(stats.read_text().splitlines()))
        assert len(rows) == n and all(int(r['draws']) == int(r['submissions']) == 3 for r in rows)
        assert all(int(r['readback_bytes']) == 0 and float(r['gpu_ms']) > 0 for r in rows)


run('desktop', True, False)
run('projection', False, True)
run('both', True, True)
for args, message in [
    (['--fps', '60', '--avatar', 'missing.vrm'], 'scene option --avatar'),
    (['--headless', '--window', '320x180'], '--window conflicts with --headless')
]:
    bad = subprocess.run([exe, '--program', package, *args, '--frames', '1'],
                         cwd=out, timeout=10, capture_output=True, text=True, errors='replace')
    assert bad.returncode and message in bad.stderr and 'device=' not in bad.stdout
