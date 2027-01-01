"""A cold Session must survive missing provider files on the next reload."""
from pathlib import Path
import argparse
import os
import shutil
import subprocess
import tempfile


def run(check, mode):
    source = check.parent
    with tempfile.TemporaryDirectory(prefix='无物理 ', dir=source.parent) as name:
        directory = Path(name)
        standalone = directory / check.name
        shutil.copyfile(check, standalone)
        shutil.copyfile(source / 'SDL3.dll', directory / 'SDL3.dll')
        env = dict(os.environ)
        system = Path(env['SYSTEMROOT'])
        env['PATH'] = os.pathsep.join(str(item) for item in (system / 'System32', system))

        def reject(label):
            # The data root intentionally contains every DLL. A provider
            # must not be looked up relative to the active scene or cwd.
            process = subprocess.run([standalone, source, '--provider-reject'], cwd=source,
                                     env=env, timeout=60, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            text = process.stdout.decode('utf-8', errors='replace')
            if process.returncode or text.count('provider rejection=') != 2 or 'PASS activation' not in text:
                raise RuntimeError(f'{label} failed with {process.returncode}: {text[-1500:]}')
            print(label, 'rejections=2 current world preserved')

        if mode == 'MODULE':
            reject('missing module')
            shutil.copyfile(source / 'studio_physx.dll', directory / 'studio_physx.dll')
        for path in source.glob('PhysX*.dll'):
            if path.name != 'PhysXCooking_64.dll':
                shutil.copyfile(path, directory / path.name)
        reject('missing dependency')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check', type=Path, required=True)
    parser.add_argument('--mode', choices=['MODULE', 'BUILTIN'], required=True)
    args = parser.parse_args()
    run(args.check.resolve(strict=True), args.mode)
