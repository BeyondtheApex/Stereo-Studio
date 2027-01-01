"""Read-only audit of the scene package transition. No execution or shader translation."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import bundle
from workloads import read, require, sha

STAGES = {'vertex': 0, 'fragment': 4, 'compute': 5}


def instructions(code):
    require(len(code) >= 20 and not len(code) % 4, 'Incomplete SPIR-V')
    words = struct.unpack(f'<{len(code)//4}I', code)
    require(words[0] == 0x07230203 and words[4] == 0, 'Invalid SPIR-V header')
    operations = []
    at = 5
    while at < len(words):
        size = words[at] >> 16
        require(size and at + size <= len(words), 'Malformed SPIR-V instruction')
        operations.append((words[at] & 65535, *words[at+1:at+size]))
        at += size
    return words[:5], operations


def entry_instruction(op, expected, stage):
    require(len(op) >= 4 and op[0] == 15 and op[1] == STAGES[stage], 'SPIR-V execution model changed')
    size = (len(expected) + 4) // 4
    require(len(op) >= 3 + size and struct.pack(f'<{size}I', *op[3:3+size]) ==
            expected.encode('ascii').ljust(4*size, b'\0'), 'Unexpected SPIR-V entry')
    return (*op[:3], *op[3+size:])


def empty_fragment(code):
    """The only new entry may return immediately without writing anything."""
    _, ops = instructions(code)
    require([i[0] for i in ops] == [17, 14, 15, 16, 3, 5, 19, 33, 54, 248, 253, 56],
            'Shadow fragment is not empty')
    entry = entry_instruction(ops[2], 'shadowDepth', 'fragment')
    require(len(entry) == 3 and ops[0] == (17, 1) and ops[1] == (14, 0, 1)
            and ops[3] == (16, entry[2], 7) and ops[8][2] == entry[2]
            and ops[10] == (253,) and ops[11] == (56,), 'Unexpected shadow fragment behavior')


def compare_stage(old, new, spec):
    """Inspect all words, allowing only the entry spelling and the fixed set-one relocation."""
    header, before = instructions(old)
    other, after = instructions(new)
    require(header == other and len(before) == len(after), 'Shader header or instruction count changed')
    sets = {i[1]: i[3] for i in before if len(i) == 4 and i[0] == 71 and i[2] == 34}
    require(all(index in (0, 1) for index in sets.values()), 'Unexpected descriptor set')
    names = {i[1]: struct.pack(f'<{len(i)-2}I', *i[2:]).rstrip(b'\0') for i in before if i[0] == 5 and len(i) > 2}
    slots, moved, entries = {}, [], 0
    for index, (a, b) in enumerate(zip(before, after, strict=True)):
        if a[0] == 15:  # OpEntryPoint
            entries += 1
            left = entry_instruction(a, 'main', spec['stage'])
            right = entry_instruction(b, spec['entry'], spec['stage'])
            require(left == right, 'Entry function or interface changed')
            continue
        expected = a
        if a[0] == 71 and len(a) == 4:  # OpDecorate
            _, var, decoration, value = a
            if decoration == 34:  # DescriptorSet
                expected = (*a[:3], 0)
            if decoration == 33:  # Binding
                require(var in sets and (sets[var] == 0 or value < 4), 'Unexpected material slot')
                if sets[var] == 1:
                    expected = (*a[:3], value+20)
                    moved.append([value, value+20])
                require(expected[3] not in slots, 'Aliased material binding')
                slots[expected[3]] = names.get(var)
        require(expected == b, f'Instruction {index} opcode {a[0]} changed')
    args = spec['args']
    require(entries == 1 and len(slots) == len(sets) == len(args)
            and slots == {arg['binding']: arg['name'].encode('ascii') for arg in args},
            'Template and SPIR-V descriptors differ')
    return dict(instructions=len(before), retained=len(slots), set1To0=sorted(moved))


# Recorded independently of the current authoring sources. The original
# transition covered 14 stock entries. A later host added two native stages
# for masked actors. Neither has an older flat instruction stream.
CUTOUT = {'shadowCutoutVertex', 'shadowCutoutDepth'}
CUTOUT_DESCRIPTOR = '190b633b417dde50c5a1694742dd9bb78a0c93a23d8942cdee69b8da7c1f9132'


def native_additions(document):
    retained = {field: {k: v for k, v in document[field].items() if k in CUTOUT}
                for field in ('entries', 'streams')}
    if not any(retained.values()):
        return set()
    encoded = json.dumps(retained, sort_keys=True, separators=(',', ':')).encode()
    require(hashlib.sha256(encoded).hexdigest() == CUTOUT_DESCRIPTOR,
            'Unexpected cutout module, interface or partial pair')
    return CUTOUT


def library(previous: Path, current: Path, *, shading=None):
    """Check every built-in or custom alias, including stages inactive in this replay."""
    manifest = (current/'templates.json').read_bytes()
    additions = set()
    if shading is None:
        additions = native_additions(json.loads(manifest))
        aliases = {**bundle.GPU['scene'], **bundle.GPU['native']}
        for name in CUTOUT - additions:
            del aliases[name]
        fingerprint = None
        old = {p.stem: sha(p) for p in previous.glob('*.spv')}
    else:
        first = read(previous/'manifest.json')
        second = read(current/'manifest.json')
        aliases, fingerprint = bundle.module_layout(shading, (current/'manifest.json').read_bytes())
        require(first['version'] == 1 and first['module'] == previous.name and second['module'] == current.name,
                'Wrong old or new shader module')
        for k in ('rendererABI', 'gpuLayout', 'contract', 'filters'):
            require(first.get(k) == second.get(k), 'Shader manifest changed '+k)
        old = first['hashes']
    keys, data = bundle.template_data(manifest, aliases, fingerprint)
    spec = json.loads(data)['entries']
    extra = {'shadowDepth'} | additions
    require(set(keys) == set(old) | extra and not extra.intersection(old), 'Wrong stage inventory')
    require(not list(current.glob('*.spv')) and {p.stem for p in previous.glob('*.spv')} == set(old),
            'Unexpected flat shader file')
    require({p.name for p in (current/'.studio/renderer').iterdir()} == {v+'.spv' for v in keys.values()},
            'Unexpected scene shader')
    result = {}
    for name, key in keys.items():
        path = current/bundle.shader_blob(key)
        require(sha(path) == key, 'Corrupt template module '+name)
        if name in additions:
            result[name] = dict(added='actor-cutout', module=key, descriptor=CUTOUT_DESCRIPTOR)
            continue
        if name == 'shadowDepth':
            require(not spec[name]['args'] and not spec[name]['constants'], 'Unexpected shadow fragment resources')
            empty_fragment(path.read_bytes())
            result[name] = dict(added='empty-fragment', module=key)
            continue
        reference = previous/(name+'.spv')
        require(sha(reference) == old[name], 'Corrupt archived module '+name)
        try:
            proof = compare_stage(reference.read_bytes(), path.read_bytes(), spec[name])
        except ValueError as error:
            raise ValueError(f'{name} in {current}: {error}') from error
        result[name] = dict(before=old[name], after=key, entry=spec[name]['entry'], **proof)
    return result


def program(previous: Path, current: Path):
    a, b = read(previous), read(current)
    if 'shading' not in a:
        require(a == b, f'Changed IR {current}')
        return {}
    old = a['shading']['module']
    new = b['shading']['module']
    a['shading']['module'] = new
    require(a == b, f'Program changed outside shader handle {current}')
    return library(previous.parent/'.studio/pipelines'/old, current.parent/'.studio/pipelines'/new,
                   shading=b['shading'])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline', type=Path, required=True, help='Old compiled cases')
    parser.add_argument('--candidate', type=Path, required=True, help='New compiled cases')
    parser.add_argument('--before-library', type=Path, required=True, help='Old bin/spv')
    parser.add_argument('--after-library', type=Path, required=True, help='New bin/spv')
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    sys.path.insert(0, str(TOOLS.parent/'tests/authoring'))
    from style_equivalence import CASES
    result = {'default': library(args.before_library, args.after_library)}
    for root, names in CASES.items():
        for name in names:
            relative = Path(root)/(name+'.ir.json')
            result[relative.as_posix()] = program(args.baseline/relative, args.candidate/relative)
    with args.out.open('x', encoding='utf8') as output:
        json.dump(result, output, indent=2)
    stages = [stage for entries in result.values() for stage in entries.values()]
    unchanged = sum('added' not in s for s in stages)
    empty = sum(s.get('added') == 'empty-fragment' for s in stages)
    cutout = sum(s.get('added') == 'actor-cutout' for s in stages)
    print(f'{unchanged} unchanged instruction streams, {empty} empty fragments, {cutout} cutout entries')


if __name__ == '__main__':
    main()
