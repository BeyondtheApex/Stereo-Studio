"""Build the pinned PhysX-Vulkan SDK with the same release settings in Studio and isolated tests."""
import argparse
import hashlib
import re
from pathlib import Path
import subprocess
from typing import BinaryIO


MODULES = ('PhysX_64.dll', 'PhysXCommon_64.dll', 'PhysXCooking_64.dll', 'PhysXFoundation_64.dll')


def release_dir(sdk: Path) -> Path:
    binaries = list((sdk/'lib/bin').glob('*/release/PhysX_64.dll'))
    if len(binaries) != 1:
        raise ValueError(f'Expected a single PhysX release DLL under {sdk}')
    return binaries[0].parent


def modules(directory: Path) -> dict[str, str]:
    result = {}
    for name in MODULES:
        path = directory/name
        if not path.is_file():
            raise ValueError(f'Missing PhysX-Vulkan module: {name}')
        result[name] = hashlib.sha256(path.read_bytes()).hexdigest()
    return result


def record(revision: str, hashes: dict[str, str]) -> str:
    return revision + '\n' + ''.join(f'{hashes[name]}  {name}\n' for name in MODULES)


def verify_release(sdk: Path, expected: str | None = None, *, legacy_baseline: bool = False):
    """Read one canonical record. Legacy controls also need a byte-matched reference player."""
    stamp = (sdk/'parity.txt').read_text(encoding='ascii')
    revision = stamp[:40]
    if not re.fullmatch('[0-9a-f]{40}', revision) or (expected is not None and revision != expected):
        raise ValueError('Stale or invalid PhysX-Vulkan revision. Rebuild the SDK.')
    folder = release_dir(sdk)
    hashes = modules(folder)
    if stamp != record(revision, hashes):
        if not (legacy_baseline and stamp.split() == [revision, hashes['PhysX_64.dll']]):
            raise ValueError('Missing or obsolete PhysX release. Rebuild the PhysX-Vulkan SDK.')
    return folder, revision, hashes


def needs_clean_build(sdk: Path) -> bool:
    """A newer foreign DLL can look up to date to Ninja. Never re-stamp a mixed installation."""
    if not (sdk/'parity.txt').exists() and not any((sdk/'lib/bin').glob('*/release/PhysX*_64.dll')):
        return False
    try:
        verify_release(sdk)
    except (OSError, ValueError):
        return True
    return False


def build_sdk(clone: Path, sdk: Path, jobs: int, log: BinaryIO | None = None, *,
              configure: bool = True, clean: bool = False) -> Path:
    """Build a checked-out tree and return its DLL directory. The caller selects and checks the revision."""
    if jobs < 1:
        raise ValueError('Expected a positive SDK build worker count')
    source = (clone / 'physx').resolve(strict=True)
    build = sdk.resolve()

    def cmake(*args):
        subprocess.run(['cmake', *args], stdout=log, stderr=subprocess.STDOUT, check=True)

    if configure:
        cmake('-S', source, '-B', build, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=release',
              '-DPX_GENERATE_VULKAN_PROJECTS=ON', '-DPX_GENERATE_GPU_PROJECTS=OFF',
              '-DPX_BUILDSNIPPETS=OFF', '-DPX_BUILDPVDRUNTIME=OFF',
              '-DPX_GENERATE_STATIC_LIBRARIES=OFF', '-DNV_USE_STATIC_WINCRT=OFF',
              f'-DPX_OUTPUT_BIN_DIR={build.as_posix()}/bin', f'-DPX_OUTPUT_LIB_DIR={build.as_posix()}/lib',
              f'-DPX_OUTPUT_DLL_DIR={build.as_posix()}/bin')
    else:
        lines = (build/'CMakeCache.txt').read_text(encoding='utf8').splitlines()
        origin, = (Path(line.partition('=')[2]) for line in lines if line.startswith('CMAKE_HOME_DIRECTORY:INTERNAL='))
        if not origin.samefile(source):
            raise ValueError(f'SDK build tree belongs to another source directory: {origin}')
    refresh = ['--clean-first'] if clean else []
    cmake('--build', build, *refresh, '--parallel', str(jobs), '--target', 'PhysX', 'PhysXExtensions', 'PhysXCooking')
    return release_dir(build)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('clone', type=Path)
    parser.add_argument('sdk', type=Path)
    parser.add_argument('--jobs', type=int, required=True)
    parser.add_argument('--pinned', action='store_true', help='Require a clean engine lock and record the release modules')
    args = parser.parse_args()
    if args.pinned:
        import physx_lock
        revision = physx_lock.check(args.clone)
    folder = build_sdk(args.clone, args.sdk, args.jobs, clean=args.pinned and needs_clean_build(args.sdk))
    if args.pinned:
        if revision != physx_lock.check(args.clone):
            raise ValueError('The SDK source changed during the build')
        stamp = args.sdk/'parity.txt'
        pending = stamp.with_suffix('.pending')
        contents = record(revision, modules(folder))
        if not stamp.is_file() or stamp.read_bytes() != contents.encode('ascii'):
            pending.write_text(contents, encoding='ascii', newline='\n')
            pending.replace(stamp)
        print('PhysX-Vulkan', physx_lock.branch, contents, end='')
