"""Archive cold-player and relocated-package shader closure, including duplicate ZIPs."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2]/'tools'))
import bundle as b

BLOB = re.compile(r'(?:.*?/)?\.studio/(renderer|compute)/([0-9a-f]{64})\.spv')


def blobs(files):
    modules = {}
    for name, row in files.items():
        if not name.casefold().endswith('.spv'):
            continue
        match = BLOB.fullmatch(name)
        b.check(match and match[2] == row['sha256'], f'Unexpected shader name or digest: {name}')
        modules[name] = match[1]
    return sorted(modules)


def player(directory):
    source = directory / 'spv'
    entries, _ = b.template_data((source/'templates.json').read_bytes(), {**b.GPU['scene'], **b.GPU['native']})
    expected = {'spv/' + b.shader_blob(key) for key in entries.values()}
    files = {f.relative_to(directory).as_posix(): {'sha256': b.sha(f)} for f in directory.rglob('*')
             if f.is_file() and f.suffix.casefold() == '.spv'}
    paths = blobs(files)
    b.check(set(paths) == expected, f'Unreferenced or missing player SPIR-V in {directory}')
    return dict(path=str(directory), player=b.sha(directory/b.APP), shaders=paths,
                templates=['spv/templates.json'], entries=entries)


def package(path):
    # Verify the ZIP or directory itself. This repeats alias, hash, package
    # subset, SPIR-V, inventory and unexpected-file checks independently.
    files = b.verify(path)['files']
    return dict(path=str(path), player=files[b.APP]['sha256'], shaders=blobs(files),
                templates=sorted(name for name in files if name.endswith('/templates.json')))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--bin', type=Path, required=True, help='Full installed player directory')
    parser.add_argument('--packages', type=Path, nargs='+', required=True, help='Separate relocation and pressure outputs')
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    original = player(args.bin.resolve(strict=True))
    results = [original]
    for directory in args.packages:
        root = directory.resolve(strict=True)
        paths = sorted([*(p.parent for p in root.rglob(b.MANIFEST)), *root.rglob('*.zip')])
        b.check(paths, f'No relocation outputs in {root}')
        for path in paths:
            result = package(path)
            b.check(result['player'] == original['player'], f'Wrong installed player in {path}')
            results.append(result)
    with args.out.open('x', encoding='utf8') as output:
        json.dump(results, output, indent=2, ensure_ascii=False)
        output.write('\n')
    print('players including ZIPs',len(results),'template stores',sum(len(r['templates']) for r in results),
          'content-addressed SPIR-V files',sum(len(r['shaders']) for r in results))


if __name__ == '__main__':
    main()
