"""Verify the exact PhysX-Vulkan main revision used by the engine and its release DLLs."""
from pathlib import Path
import json
import subprocess

root = Path(__file__).resolve().parents[1]
branch = 'main'
baseline = json.loads((root/'dependencies.json').read_text(encoding='utf8'))['px'][1]


def check(target: Path) -> str:
    def git(*args):
        return subprocess.check_output(['git','-C',target,*args], text=True).strip()

    current = git('branch','--show-current')
    revision = git('rev-parse','HEAD')
    if git('status','--porcelain','--untracked-files=no'):
        raise ValueError(f'{target} has modified tracked files')
    if current != branch or revision != baseline:
        raise ValueError(f'{target} must use the pinned PhysX-Vulkan {branch} revision {baseline}')
    return revision


if __name__ == '__main__':
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('checkout', type=Path)
    parser.add_argument('--release', type=Path, nargs=2, metavar=('SDK', 'BIN'))
    args = parser.parse_args()
    revision = check(args.checkout)
    if args.release:
        from build_sdk import verify_release
        sdk, expected_bin = args.release
        folder, _, hashes = verify_release(sdk, revision)
        if not folder.samefile(expected_bin):
            raise ValueError('PhysX libraries and DLLs belong to different SDK builds')
        print(';'.join(hashes))
    else:
        print(revision)
