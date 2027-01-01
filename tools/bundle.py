"""Build a relocatable Windows Stereo Studio performance from a compiled IR.

Only the build machine needs Python, the engine tree and the SDK notices.
The application is packaged byte-for-byte. No source compilation, downloads,
registry edits, user PATH lookup, system DLL copying or launch is performed.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import re
import shutil
import stat
import struct
import sys
import tempfile
import zipfile
import zlib
from pathlib import Path, PurePosixPath
from urllib.parse import unquote

ROOT = Path(__file__).resolve().parent.parent
APP = 'studio.exe'
PROGRAM = 'authoring/studio.ir.json'
MANIFEST = 'bundle.json'
FORMAT = 'stereo-studio-bundle'
# Standalone verifier, regenerated from contracts/gpu.tsp by contracts/build.mjs
GPU = {"abi":{"version":4,"oldest":3},"digest":"49470dc83fecd4ad467772faf0bb5ed7b915798adf0dc8de9e0444c863eccd1d","scene":{"skin":["skin","compute"],"surfaceVertex":["surfaceVertex","vertex"],"surfacePixel":["surfacePixel","fragment"],"emissionVertex":["emissionVertex","vertex"],"emissionPixel":["emissionPixel","fragment"],"surfaceGrid":["surfaceGrid","vertex"],"liquidSurface":["liquidSurface","compute"],"shadowVertex":["shadowVertex","vertex"],"shadowDepth":["shadowDepth","fragment"],"fullscreen":["fullscreen","vertex"],"develop":["develop","fragment"],"present":["present","fragment"]},"native":{"skinPressure":["skin","compute"],"shadowCutoutVertex":["shadowCutoutVertex","vertex"],"shadowCutoutDepth":["shadowCutoutDepth","fragment"],"integrateExposure":["integrateExposure","compute"]}}  # Generated renderer contract
ABI = GPU['abi']['version']
READABLE_ABIS = tuple(range(GPU['abi']['oldest'], ABI+1))
STAGES = tuple(GPU['scene'])
MAX_FILE = 512 << 20
MAX_MANIFEST = 8 << 20
MAX_FILES = 32768
CHUNK = 1 << 20
HEX64 = re.compile('[0-9a-f]{64}')
BUILTINS = {
    '6241e2c7e4cd75aa4f303919b1fe78407bb5d30baa2f6b874f6fb9054420dc83':
        'Grab3D, Woman in Sweater, https://grab3d.com/models/characters/woman-in-sweater/',
    'fd28741177f5dda9942aa444b3035d11d07d80f7b70044445ececb1586d98d5f':
        'Grab3D, Man in T-Shirt, https://grab3d.com/models/characters/man-in-t-shirt/',
    'a3b46289efc599eec4e3e1344e8058f08c75131cbabc15f9fcb90162b91b4f10': 'Studio facial measurements',
    '12c99714f3cb4d2d41879790e113818b42c80ee572d583ecfa40dfd538a55f13': 'Companion facial measurements',
    '89ee1ab24781e9d9fc532cc74c35aaa12ea4b30ec25021bfae7cd460dfcc1e95': 'Studio gesture library',
}


def check(ok, message):
    if not ok:
        raise ValueError(message)


def digest(stream):
    h = hashlib.sha256()
    while block := stream.read(CHUNK):
        h.update(block)
    return h.hexdigest()


def sha(path):
    with path.open('rb') as f:
        return digest(f)


def checked_name(name):
    """Validate before joining, including on a non-Windows verification host."""
    check(isinstance(name, str) and 0 < len(name) <= 1024, 'Empty or oversized file name')
    for part in name.split('/'):
        check(part and not part.endswith(('.', ' ')) and len(part) <= 255
              and not re.search(r'[\\<>:"|?*\x00-\x1f]', part)
              and not re.fullmatch(r'(?i)(CON|CONIN\$|CONOUT\$|AUX|NUL|PRN|(?:COM|LPT)[0-9¹²³])',
                                   part.split('.')[0].rstrip()), f'Unsafe Windows path {name!r}')
    return name


def local(root, name):
    name = checked_name(name)
    root = root.resolve()
    file = root / name
    check(file.resolve().is_relative_to(root), f'Path leaves its resource directory: {name}')
    return file


def read_json(data):
    def unique(pairs):
        obj = dict(pairs)
        check(len(obj) == len(pairs), 'Duplicate key in JSON')
        return obj
    return json.loads(data, object_pairs_hook=unique)


def check_portable(obj):
    if isinstance(obj, dict):
        for key, x in obj.items():
            check_portable(key)
            check_portable(x)
    elif isinstance(obj, list):
        for x in obj:
            check_portable(x)
    elif isinstance(obj, str):
        check(not re.match(r'(?i)^(?:[a-z]:[\\/]|[\\/]|file:)', obj), 'Absolute path in program or metadata')
    elif isinstance(obj, float):
        check(math.isfinite(obj), 'Non-finite number in program or metadata')


def compute_only(ir):
    return ir.get('format') == 'studio-compute'


def presentation_kernel(ir):
    """Check the scene envelope even when the plan explicitly bypasses sampling.

    This file also runs by itself on the distribution machine. Only inspect the
    fields needed to discover modules. Stream ABI and device limits belong to
    the generated contract, authoring checks and native admission.
    """
    contract = ir.get('contract')
    startup = 'runtime' in ir
    sampling = 'presentation' in ir
    if not (startup or sampling or isinstance(contract, dict) and
            ('startup' in contract or 'presentation' in contract)):
        return None
    check(not compute_only(ir), 'Runtime and presentation require a scene')
    expected = {'major': 1, 'minor': 0}
    if startup:
        expected['startup'] = 1
    if sampling:
        expected['presentation'] = 1
    check(contract == expected and all(type(v) is int for v in contract.values()),
          'Missing or inconsistent scene contract for runtime or presentation')
    check(not startup or isinstance(ir['runtime'], dict), 'Expected a runtime object')
    if not sampling:
        return None
    plan = ir['presentation']
    check(isinstance(plan, dict) and set(plan) <= {'transform'}, 'Invalid presentation plan')
    if not plan:
        return None
    kernel = plan['transform']
    check(isinstance(kernel, dict) and isinstance(kernel.get('streams'), list) and kernel['streams']
          and type(kernel.get('threads')) is int and kernel['threads'] > 0
          and all(isinstance(kernel.get(k), str) and kernel[k] for k in ('name', 'entry')),
          'Invalid presentation transform')
    return kernel


def program(data):
    check(len(data) < 32 << 20, 'Program exceeds 32 MiB')
    ir = read_json(data)
    check(type(ir['version']) is int and ir['version'] == 1, 'Expected version 1 IR')
    if compute_only(ir):
        check('compute' in ir and 'contract' in ir and 'shading' not in ir, 'Missing compute document')
    else:
        views = ir.get('views') == ['left', 'right'] if 'views' in ir else isinstance(ir.get('outputs'), dict)
        check(ir['format'] == 'stereo-studio' and views, 'Expected stereo-studio v1 IR')
    presentation_kernel(ir)
    check_portable(ir)
    return ir


class Sink:
    """Write to fresh private staging. Hash the same bytes that are published."""
    def __init__(self, folder):
        self.root = folder
        self.files = {}
        self.names = set()

    def add(self, name, source):
        key = checked_name(name).casefold()
        check(len(self.files) < MAX_FILES and key not in self.names, f'Duplicate or excess file: {name}')
        self.names.add(key)
        dest = self.root / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        if isinstance(source, Path):
            before = source.stat()
            check(stat.S_ISREG(before.st_mode) and 0 < before.st_size <= MAX_FILE,
                  f'Invalid or oversized source {source}')
            shutil.copyfile(source, dest)
            after = source.stat()
            check((before.st_ino, before.st_size, before.st_mtime_ns) ==
                  (after.st_ino, after.st_size, after.st_mtime_ns), f'Changed during copy: {source}')
        else:
            dest.write_bytes(source.encode('utf-8') if isinstance(source, str) else source)
        self.files[name] = {'bytes': dest.stat().st_size, 'sha256': sha(dest)}
        return dest


def asset_names(ir, *, include_lead=True):
    """One resource may be used as both motion and character, by many roles."""
    result = {}
    if compute_only(ir):
        return result
    for i, actor in enumerate([ir, *ir.get('cast', {}).get('roles', [])]):
        skeleton = actor.get('skeleton', {})
        name = skeleton.get('asset', 'assets/characters/studio.glb' if i == 0 else '')
        if i or include_lead:
            result[checked_name(name)] = True
        for item in skeleton.get('sources', []):
            result.setdefault(checked_name(item['asset']), False)
    for name in result:
        check(name.endswith(('.gltf', '.glb')), f'Expected a local glTF skeleton or motion: {name}')
    return result


def local_resources(file):
    """Enumerate the URI forms read by character/Import.cpp (including GLB)."""
    with file.open('rb') as f:
        if file.suffix == '.glb':
            magic, version, size, length, kind = struct.unpack('<4sIII4s', f.read(20))
            check(magic == b'glTF' and version == 2 and size == file.stat().st_size
                  and kind == b'JSON' and 0 < length <= size - 20, f'Invalid GLB: {file.name}')
            gltf = read_json(f.read(length))
        else:
            gltf = read_json(f.read())
    for group in ('buffers', 'images'):
        for entry in gltf.get(group, []):
            if 'uri' not in entry:
                continue
            uri = entry['uri']
            if uri.startswith('data:'):
                check(';base64,' in uri, 'Only base64 data URIs are supported')
                continue
            name = checked_name(unquote(uri, encoding='utf-8', errors='strict'))
            # A referenced executable, PDB, or source file is never an asset.
            check(name.lower().endswith(('.bin', '.buffer', '.dat', '.png', '.jpg', '.jpeg',
                                         '.bmp', '.tga', '.hdr', '.webp', '.ktx2', '.gif')),
                  f'Unsupported external {group} resource: {name}')
            yield name


def gather_assets(sink, ir, roots, *, avatar=None):
    copied = {}
    unknown = []
    credits = []
    total = 0

    def add(name, source):
        nonlocal total
        dest = 'authoring/' + name
        if dest in copied:
            check(copied[dest] == source.resolve(), f'Conflicting resource: {name}')
            return sink.root / dest
        target = sink.add(dest, source)
        record = sink.files[dest]
        total += record['bytes']
        copied[dest] = source.resolve()
        if record['sha256'] in BUILTINS:
            credits.append(f"{dest} - {BUILTINS[record['sha256']]}")
        else:
            unknown.append(dest)
        return target

    def gather(name, character, source):
        dest = add(name, source)
        prefix = PurePosixPath(name).parent
        for uri in local_resources(dest):
            add((prefix / uri).as_posix(), local(source.parent, uri))
        if character:
            face = local(source.parent, source.with_suffix('.face.json').name)
            if face.is_file():
                add((prefix / face.name).as_posix(), face)
    if avatar:
        name, source = avatar
        check(not compute_only(ir) and name.endswith(('.gltf', '.glb')), 'Expected a scene glTF avatar')
        gather(checked_name(name), True, source)
    # A lead replacement leaves explicitly declared motion sources and roles intact.
    for name, character in asset_names(ir, include_lead=not avatar).items():
        source = next((f for root in roots if (f := local(root, name)).is_file()), None)
        check(source is not None, f'Missing skeleton or motion: {name}')
        gather(name, character, source)
    if any('Grab3D' in text for text in credits):
        sink.add('licenses/Grab3D.txt', ROOT / 'assets/characters/LICENSE.txt')
    if credits:
        sink.add('licenses/Asset-credits.txt', '\n'.join(credits) + '\n')
    return {'files': sorted(copied), 'bytes': total, 'unrecognized': sorted(unknown)}


def pipeline(ir):
    filters = ir.get('shading', {}).get('filters', {})
    for node in ir.get('nodes', []):
        if node.get('op') == 'filter':
            check(isinstance(filters, dict) and isinstance(node.get('kernel'), str)
                  and node['kernel'] in filters, 'Undeclared filter in shader graph')
    if 'shading' not in ir:
        return 'spv', None
    shading = ir['shading']
    module = shading['module']
    check(shading['version'] == 1 and HEX64.fullmatch(module), 'Invalid shader module')
    return 'authoring/.studio/pipelines/' + module, module


def module_layout(shading, data):
    """Use the program's declarations, never directory contents, as the pass list."""
    check(0 < len(data) < 65536, 'Missing or oversized shader manifest')
    manifest = read_json(data)
    check_portable(manifest)
    check('gpuLayout' not in manifest or manifest['gpuLayout'] == GPU['digest'], 'Stale GPU layout')
    check(manifest['version'] == 2 and manifest['module'] == shading['module']
          and type(manifest.get('rendererABI')) is int and manifest['rendererABI'] in READABLE_ABIS,
          'Stale shader module or incompatible renderer ABI')
    contract = [[p['name'], p['width']] for p in shading['params']]
    check(contract == manifest['contract'], 'Shader parameter layout does not match the IR')
    stages = list(STAGES)
    if 'filters' in shading or 'filters' in manifest:
        filters = shading.get('filters')
        check(isinstance(filters, dict) and
              json.dumps(filters, sort_keys=True) == json.dumps(manifest.get('filters'), sort_keys=True),
              'Shader filters differ between IR and manifest')
        # Mirrors authoring/scene/filters.ts. Include declared stages even when
        # this playback mode does not traverse the corresponding graph nodes.
        check(len(filters) <= 16, 'Too many shader filters')
        types = ('linear', 'mask', 'field')
        for name, spec in filters.items():
            check(re.fullmatch('[A-Za-z][A-Za-z0-9_]{0,47}', name) and isinstance(spec, dict) and
                  set(spec) == {'name', 'inputs', 'output', 'divisor'} and spec['name'] == name,
                  f'Invalid shader filter declaration: {name!r}')
            check(isinstance(spec['inputs'], list) and 1 <= len(spec['inputs']) <= 3
                  and all(t in types for t in spec['inputs'])
                  and spec['output'] in types and type(spec['divisor']) is int
                  and spec['divisor'] in (1, 2, 4), f'Invalid shader filter contract: {name}')
            stages.append('filter_' + name)
    check(len(stages) == len({stage.casefold() for stage in stages}), 'Ambiguous shader stage names')
    template = manifest.get('templates')
    check(isinstance(template, str) and HEX64.fullmatch(template), 'Invalid shader template digest')
    return {key: GPU['scene'].get(key, [key, 'fragment']) for key in stages}, template


def template_data(data, expected, fingerprint=None, subset=False):
    """Admit the exact alias set. Only a built-in source library can be narrowed for publication."""
    check(0 < len(data) <= 2 << 20, 'Missing or oversized shader templates')
    if fingerprint:
        check(hashlib.sha256(data).hexdigest() == fingerprint, 'Shader template digest mismatch')
    doc = read_json(data)
    check(isinstance(doc, dict) and set(doc) == {'version', 'entries', 'streams'} and doc['version'] == 1
          and isinstance(doc['entries'], dict) and isinstance(doc['streams'], dict), 'Invalid shader templates')
    entries = doc['entries']
    needed = set(expected)
    check(needed.issubset(entries), f'Missing shader entries: {sorted(needed.difference(entries))}')
    allowed = set(GPU['scene']) | set(GPU['native']) if subset else needed
    check(allowed.issuperset(entries), f'Unexpected shader entries: {sorted(set(entries).difference(allowed))}')
    for name, (entry, stage) in expected.items():
        shader = entries[name]
        check(isinstance(shader, dict) and set(shader) == {'module', 'stage', 'entry', 'args', 'constants'}
              and shader['stage'] == stage and shader['entry'] == entry
              and isinstance(shader['module'], str) and HEX64.fullmatch(shader['module']),
              f'Invalid shader template: {name}')
        args = shader['args']
        check(isinstance(args, list) and len(args) <= 64 and all(
                isinstance(a, dict) and set(a) <= {'name', 'binding', 'access', 'sampler'}
                and isinstance(a.get('name'), str) and type(a.get('binding')) is int
                and 0 <= a['binding'] <= 4095 and a.get('access') in
                ('uniform', 'read', 'write', 'update', 'sample', 'sampler') and
                ('sampler' not in a or a['access'] == 'sampler' and a['sampler'] in
                 ('nearest-clamp', 'linear-clamp', 'trilinear-repeat', 'linear-less-equal')) for a in args)
              and len({a['binding'] for a in args}) == len({a['name'] for a in args}) == len(args)
              and isinstance(shader['constants'], list) and len(shader['constants']) <= 32
              and all(type(v) is int and v == 0 for v in shader['constants']), f'Invalid shader slots: {name}')
    check(all(key in entries and entries[key]['stage'] == 'vertex' for key in doc['streams']),
          'Invalid shader streams')
    if subset:
        doc['entries'] = {k: entries[k] for k in expected}
        doc['streams'] = {k: layout for k, layout in doc['streams'].items() if k in expected}
        data = json.dumps(doc, separators=(',', ':')).encode('utf-8')
    return {name: entries[name]['module'] for name in expected}, data


def shader_blob(key):
    return '.studio/renderer/' + key + '.spv'


def builtins_layout(ir):
    return {**({} if 'shading' in ir else GPU['scene']),
            **{key: GPU['native'][key] for key in native_stages(ir)}}


def native_stages(ir):
    """Native passes are independent of the authored shading module."""
    if compute_only(ir):
        return ()
    node = ir
    for field in ('world', 'physics', 'hand'):
        node = node.get(field, {})
        check(isinstance(node, dict), f'Expected an object in world.physics.hand at {field}')
    # Imported actor materials may change during a scene's lifetime.
    stages = ('integrateExposure', 'shadowCutoutVertex', 'shadowCutoutDepth')
    if 'pressure' in node:
        check(isinstance(node['pressure'], dict), 'Expected a hand pressure object')
        return (*stages, 'skinPressure')
    return stages


def check_spirv(stream, size, name):
    check(20 <= size < 64000000 and size % 4 == 0 and stream.read(4) == b'\x03\x02\x23\x07',
          f'Invalid SPIR-V stage: {name}')


def compute_modules(ir):
    """Only publish the modules referenced by the immutable program."""
    result = {}

    def include(node):
        key = node.get('module')
        check(isinstance(key, str) and HEX64.fullmatch(key), 'Invalid compute module digest')
        result[f'authoring/.studio/compute/{key}.spv'] = key

    transform = presentation_kernel(ir)
    if transform is not None:
        include(transform)
    if 'compute' not in ir:
        return result
    plan = ir['compute']
    check(isinstance(plan, dict) and type(plan.get('version')) is int and plan['version'] == 1,
          'Expected compute plan version 1')
    steps = plan.get('steps')
    check(isinstance(steps, list) and 0 < len(steps) <= 4096, 'Expected compute steps')
    for node in steps:
        check(isinstance(node, dict) and isinstance(node.get('op'), str), 'Invalid compute step')
        if node['op'] != 'kernel':
            check('module' not in node, 'Unexpected module on a non-kernel step')
            continue
        include(node)
    return result


def compute_blocks(ir):
    """List raw uint32 initializers, allowing a shared file across resources."""
    if 'compute' not in ir:
        return {}
    plan = ir['compute']
    check(isinstance(plan, dict), 'Invalid compute plan')
    result = {}
    for collection in ('buffers', 'images'):
        items = plan.get(collection, [])
        check(isinstance(items, list), f'Invalid {collection}')
        for spec in items:
            check(isinstance(spec, dict), 'Invalid compute resource')
            if 'blob' not in spec:
                continue
            ref = spec['blob']
            check(isinstance(ref, dict) and set(ref) == {'sha256', 'wordCount'} and 'words' not in spec,
                  'Invalid or ambiguous word file')
            key, count = ref['sha256'], ref['wordCount']
            check(isinstance(key, str) and HEX64.fullmatch(key), 'Invalid word file digest')
            check(type(count) is int and 0 < count * 4 <= MAX_FILE, 'Invalid word file size')
            name = f'authoring/.studio/compute/{key}.bin'
            check(result.setdefault(name, (key, count * 4)) == (key, count * 4),
                  'Conflicting word file sizes')
    return result


def gather_compute(sink, ir, parent):
    for name, key in compute_modules(ir).items():
        target = sink.add(name, local(parent, name.removeprefix('authoring/')))
        record = sink.files[name]
        check(key == record['sha256'], f'Compute module digest mismatch: {name}')
        with target.open('rb') as stream:
            check_spirv(stream, record['bytes'], name)
    for name, (key, size) in compute_blocks(ir).items():
        sink.add(name, local(parent, name.removeprefix('authoring/')))
        record = sink.files[name]
        check(record['sha256'] == key and record['bytes'] == size, f'Word file mismatch: {name}')


def gather_shaders(sink, ir, parent, binary, *, builtins=None):
    gather_compute(sink, ir, parent)
    if compute_only(ir):
        return None
    dest, module = pipeline(ir)
    cold = dest.removeprefix('authoring/')
    def install(folder, source, aliases, fingerprint=None):
        path = local(source, 'templates.json')
        check(0 < path.stat().st_size <= 2 << 20, 'Missing or oversized shader templates')
        keys, doc = template_data(path.read_bytes(), aliases, fingerprint, subset=fingerprint is None)
        sink.add(folder + '/templates.json', doc)
        for stage, key in keys.items():
            relative = shader_blob(key)
            name = folder + '/' + relative
            if name in sink.files:
                continue
            target = sink.add(name, local(source, relative))
            with target.open('rb') as f:
                check_spirv(f, sink.files[name]['bytes'], name)
            check(sink.files[name]['sha256'] == key, f'Shader digest mismatch: {stage}')
    if module:
        source = local(parent, cold)
        manifest = sink.add(dest + '/manifest.json', local(source, 'manifest.json'))
        install(dest, source, *module_layout(ir['shading'], manifest.read_bytes()))
    install('spv', builtins or local(binary, 'spv'), builtins_layout(ir))
    return module


# Restrict PE resolution to the current player ABI. Unknown imports require
# explicit review instead of copying a similarly named file from the machine.
RUNTIME = {name.lower(): name for name in (
    'PhysX_64.dll', 'PhysXCommon_64.dll', 'PhysXFoundation_64.dll', 'PhysXCooking_64.dll',
    'SDL3.dll', 'openxr_loader.dll')}
SYSTEM = set('advapi32 bcrypt comdlg32 crypt32 gdi32 imm32 kernel32 ntdll ole32 oleaut32 '
             'rpcrt4 setupapi shell32 shlwapi user32 version winmm ws2_32'.split())
CRT = re.compile(r'(?:concrt140|msvcp140(?:_1|_2|_codecvt_ids|_atomic_wait)?|vcruntime140(?:_1|_threads)?)\.dll')


def imports(pe, *, include_delay=True):
    """Read PE32+ import and RVA-based delay import names without loading code."""
    data = pe.read_bytes()

    def u32(i):
        return struct.unpack_from('<I', data, i)[0]
    nt = u32(60)
    check(data[:2] == b'MZ' and data[nt:nt+6] == b'PE\0\0\x64\x86', f'Expected Windows x64: {pe.name}')
    count = struct.unpack_from('<H', data, nt+6)[0]
    opt = nt + 24
    table = opt + struct.unpack_from('<H', data, nt+20)[0]
    check(data[opt:opt+2] == b'\x0b\x02' and 0 < count <= 96, f'Invalid PE32+ header: {pe.name}')
    sections = [struct.unpack_from('<III', data, table+i*40+12) for i in range(count)]

    def offset(rva):
        for start, size, raw in sections:
            if start <= rva < start + size:
                return raw + rva - start
        raise ValueError(f'Invalid import RVA in {pe.name}')

    deps = set()
    for directory, stride in ((1, 20), (13, 32)):
        if u32(opt+108) <= directory or (directory == 13 and not include_delay):
            continue
        rva, length = struct.unpack_from('<II', data, opt+112+8*directory)
        if not rva:
            continue
        first = offset(rva)
        check(stride <= length <= 1 << 20 and first + length <= len(data), f'Invalid PE table: {pe.name}')
        for pos in range(first, first + length - stride + 1, stride):
            entry = u32(pos + (12 if directory == 1 else 4))
            if not entry:
                break
            check(directory == 1 or u32(pos) == 1, f'Unsupported delay import in {pe.name}')
            start = offset(entry)
            end = data.index(b'\0', start, start+256)
            name = data[start:end].decode('ascii').lower()
            check(re.fullmatch(r'[a-z0-9_.-]+\.dll', name), f'Invalid dependency in {pe.name}')
            deps.add(name)
        else:
            raise ValueError(f'Unterminated import table in {pe.name}')
    return sorted(deps)


SOLVER = 'studio_physx.dll'
PHYSX = {name for name in RUNTIME.values() if name.startswith('PhysX')}


def needs_solver(ir):
    """Initial simulation demand, matching World::simulate()."""
    if compute_only(ir):
        return False
    world = ir.get('world', {})
    physics = world.get('physics', {})
    return ('prop' in physics or 'hand' in physics or bool(world.get('forces')) or
            any(physics.get(name, {}).get('enabled', False) for name in ('pad', 'fluid')) or
            any(row.get('mass', 0) > 0 for row in world.get('instances', ())))


def gather_native(sink, binary, work, sdk, crt, require_solver=True, *, entry=APP, modules=()):
    # Verification is intentionally usable from a standalone copy of this
    # script. Only the build-side check needs the repository's dependency lock.
    import physx_lock
    from build_sdk import verify_release

    if crt:
        crt = crt.resolve(strict=True)
        check(re.fullmatch(r'Microsoft\.VC\d+\.CRT', crt.name, re.IGNORECASE)
              and crt.parent.name.lower() == 'x64', 'Use an authorized x64/Microsoft.VC*.CRT redist directory')
    pending = {entry: local(binary, entry)}
    for name, path in modules:
        check(name not in pending, f'Duplicate native module: {name}')
        pending[name] = path
    # The optional provider is looked up by name only after scene admission.
    if require_solver and (binary / SOLVER).is_file():
        pending[SOLVER] = local(binary, SOLVER)
    native = {}
    deferred = set()
    external = set()
    while pending:
        name, src = pending.popitem()
        if name in native:
            continue
        staged = sink.add(name, src)
        deps = native[name] = imports(staged)
        # Only frozen scene deployments can omit an unused delay thunk.
        # Never trim normal imports, generic players or provider dependencies.
        immediate = imports(staged, include_delay=False) if name == entry and not require_solver else deps
        for dll in deps:
            if dll in RUNTIME:
                target = RUNTIME[dll]
                if target in PHYSX and dll not in immediate:
                    deferred.add(target)
                    continue
                pending[target] = local(binary, target)
            elif CRT.fullmatch(dll) and crt:
                pending[dll] = local(crt, dll)
            elif dll == 'vulkan-1.dll' or CRT.fullmatch(dll) or dll.startswith('api-ms-win-') or dll[:-4] in SYSTEM:
                external.add(dll)
            else:
                raise ValueError(f'Unresolved or unapproved import {name} -> {dll}')
    check('SDL3.dll' in native and 'vulkan-1.dll' in external, 'Unexpected player runtime dependencies')
    check(not require_solver or 'PhysX_64.dll' in native, 'Missing required solver provider or PhysX dependency')
    check(sha(sdk / 'Bin/SDL3.dll') == sink.files['SDL3.dll']['sha256'], 'SDL3 does not match the selected SDK')
    pinned = None
    if PHYSX.intersection(native):
        deferred.clear()
    if PHYSX.intersection(native) or deferred:
        _, commit, hashes = verify_release(work/'build/px', physx_lock.baseline)
        if not deferred:
            for name, expected in hashes.items():
                check(name in native and sink.files[name]['sha256'] == expected, f'Mismatched PhysX library: {name}')
        pinned = {'branch': physx_lock.branch, 'base': physx_lock.baseline, 'commit': commit,
                  'patches': []}
    registration = 'module' if SOLVER in native else 'builtin' if pinned else 'none'
    result = {'imports': native, 'external': sorted(external), 'physx': pinned, 'solver': registration}
    if deferred:
        result['omittedDelayImports'] = sorted(deferred)
    return result


NOTICES = {
    'enkiTS': 'enki/License.txt',
    'EnTT': 'entt/LICENSE',
    'SPSCQueue': 'spsc/LICENSE',
    'nlohmann-json': 'json/LICENSE.MIT',
    'PhysX-repository': 'px/LICENSE.md',
    'PhysX-SDK': 'px/physx/LICENSE.md',
    'stb': 'stb/LICENSE',
    'OpenXR': 'xr/LICENSE',
    'JsonCpp': 'xr/src/external/jsoncpp/LICENSE',
}


def selected_notices(physics):
    return {name: src for name, src in NOTICES.items() if physics or not name.startswith('PhysX-')}


def gather_notices(sink, work, sdk, notices, physics=True):
    for name, src in selected_notices(physics).items():
        sink.add(f'licenses/{name}.txt', work / 'deps' / src)
    # Cover optional animation support, including when the binary was moved
    # away from its original CMake cache and cannot be classified reliably.
    for name in ('cgltf', 'ozz'):
        sink.add(f'licenses/{name}.txt', ROOT / f'src/character/vendor/{name}.LICENSE')
    fpng = (ROOT / 'src/capture/vendor/fpng/fpng.cpp').read_text(encoding='utf-8')
    block = fpng[fpng.rindex('/*'):]
    check('unlicense.org' in block, 'Missing fpng notice')
    sink.add('licenses/fpng.txt', fpng[:fpng.index('// Optional config')] + block)
    include = sdk / 'Include'
    for name, header, delimiter in (
            ('SDL3', 'SDL3/SDL.h', '*/'), ('VMA', 'vma/vk_mem_alloc.h', '#ifndef'),
            ('Vulkan-Headers', 'vulkan/vulkan.h', '*/'), ('GLM-Sun', 'glm/ext/scalar_ulp.inl', '#include')):
        start = (include / header).read_text(encoding='utf-8-sig').split(delimiter, 1)[0]
        check('Copyright' in start and len(start) < 8192, f'Unexpected SDK notice: {header}')
        if name == 'Vulkan-Headers':
            start = start[start.index('/*'):]
        sink.add(f'licenses/{name}.txt', start + ('*/\n' if delimiter == '*/' else ''))
    reflect = (sdk / 'Source/SPIRV-Reflect/spirv_reflect.c').read_text(encoding='utf-8-sig')
    notice, sep, _ = reflect.partition('*/')
    check(sep and 'Copyright' in notice and 'Apache License' in notice and len(notice) < 8192,
          'Unexpected SDK notice for SPIRV-Reflect')
    sink.add('licenses/SPIRV-Reflect.txt', 'SPIRV-Reflect\n'+notice+sep+
             '\nThe Apache 2.0 license text is included in OpenXR.txt.\n')
    # GLM offers the MIT terms. The SDK installs its headers without copying.txt.
    # Compose the same standard MIT text from the local MIT template.
    version = (include / 'glm/detail/setup.hpp').read_text(encoding='utf-8')
    glm = '.'.join(re.search(rf'#define GLM_VERSION_{k}\s+(\d+)', version)[1]
                   for k in ('MAJOR', 'MINOR', 'PATCH'))
    check(glm == '1.0.3', f'Review GLM {glm} attribution before bundling this SDK')
    terms = (ROOT / 'src/character/vendor/cgltf.LICENSE').read_text(encoding='utf-8')
    sink.add('licenses/GLM.txt', 'GLM 1.0.3\nhttps://github.com/g-truc/glm/blob/1.0.3/copying.txt\n\n'
             'Copyright (c) 2005 - G-Truc Creation\n\n' + terms[terms.index('Permission is hereby'):])
    names = []
    for i, path in enumerate(notices, 1):
        name = f'licenses/Additional-{i:02}.txt'
        check(path.suffix.lower() in ('.txt', '.md'), 'Additional notices must be text files')
        path.read_text(encoding='utf-8-sig')
        sink.add(name, path)
        names.append(name)
    return names


def scene_instructions(system_crt):
    return [
        'Stereo Studio | Windows x64',
        '',
        '请先完整解压，然后运行 studio.exe。作品已设为默认节目，可直接播放。',
        '需要支持 Vulkan 1.4 与双视图的 GPU 和驱动。使用头显还需要兼容的 OpenXR 运行环境。',
        ('需预装适用于本构建的 Microsoft Visual C++ x64 v14 运行库。'
         if system_crt else '包内含本次构建使用的 Microsoft Visual C++ 运行库。'),
        '手柄和头显为选配。按 Esc 退出。外部素材及软件许可见 licenses 文件夹。',
        '作品标记和互动可在当前目录的 captures/ 自动写入照片。',
        '只预览画面时请检查 studio.exe --help，若支持可添加 --no-capture。',
        '',
        'Extract the entire folder and run studio.exe. Use a writable location for captures.',
        'Requires Windows x64, the Vulkan loader and a Vulkan 1.4 GPU driver with stereo multiview.',
        'Use --xr only with a compatible OpenXR runtime, device and Vulkan support.',
        ('Requires the supported Microsoft Visual C++ x64 v14 Redistributable for this build.'
         if system_crt else 'MSVC runtime DLLs are supplied locally from the selected Redistributable.'),
        'The package includes no GPU driver, HMD runtime, SDK, compiler, editor or source project.',
        'Use --help for controls. Example from the extracted folder',
        'studio.exe --headless --size 640x360 --frames 2 --sequence ../frames',
        'Photo cues and interaction triggers can write into captures/ in the launch directory.',
        'For display only, add --no-capture if the packaged player lists this option under --help.',
        '',
    ]


def player_notes(metadata):
    external = metadata['native']['external']
    system_crt = any(CRT.fullmatch(x) for x in external)
    if metadata.get('programFormat') == 'studio-compute':
        lines = [
            'Stereo Studio Compute | Windows x64', '',
            '完整解压后，从包目录运行以下命令。计算程序不创建窗口。',
            'Extract the bundle. Run from the extracted directory without a display.',
            'studio.exe --headless --frames 1',
            'Use --metrics results.csv to record timings.',
            'Use --readback outputs only when the program declares named readbacks.',
            'Requires the Vulkan loader and a compatible Vulkan 1.4 driver.',
            ('Install the Microsoft Visual C++ x64 v14 Redistributable.' if system_crt
             else 'MSVC runtime DLLs are supplied locally.'),
        ]
    else:
        lines = scene_instructions(system_crt)
    lines += [
        '', 'Credits, third-party licenses and provenance',
        'See licenses/ and bundle.json. The performance and player are separate from dependency licenses.',
    ]
    if metadata['native'].get('solver') != 'none':
        lines += [
            'PhysX is a modified 5.9.1 Vulkan port. The exact upstream main revision is recorded in bundle.json.',
            'PhysX SDK copyright 2001-2004 NovodeX AG, 2004-2008 AGEIA Technologies, Inc.,',
            '2008-2026 NVIDIA Corporation & Affiliates. See PhysX-SDK.txt and PhysX-repository.txt.',
        ]
    lines += [
        'Vulkan headers and SPIRV-Reflect use Apache 2.0 (text in OpenXR.txt).',
        'VMA and SDK header notices are also included.',
        'OpenXR loader copyright 2017-2026 The Khronos Group Inc., 2017-2019 Valve Corporation,',
        '2017-2019 LunarG, Inc. Includes JsonCpp. ozz license covers optional builds.',
        '',
        'Packaging notes',
        *metadata['notes'],
    ]
    return '\ufeff' + '\r\n'.join(lines) + '\r\n'


def stage(folder, ir_file, binary, work, sdk, crt, notices):
    sink = Sink(folder)
    ir_file = ir_file.resolve(strict=True)
    ir = program(sink.add(PROGRAM, ir_file).read_bytes())
    native = gather_native(sink, binary, work, sdk, crt, needs_solver(ir))
    module = gather_shaders(sink, ir, ir_file.parent, binary)
    # Reproduce Session::resolve in order. Files are copied next to the IR so
    # runtime lookup never needs the original working directory.
    assets = gather_assets(sink, ir, [ir_file.parent, ir_file.parent.parent, binary, Path.cwd()])
    extra = gather_notices(sink, work, sdk, notices, native['physx'] is not None)
    notes = [
        'Executable and DLLs are unmodified. They may contain build/debug path strings and an optional Windows font lookup.',
        'No rights in the player, original performance or third-party assets are granted by this inventory.',
    ]
    if assets['unrecognized']:
        notes.append('Confirm rights for unrecognized assets listed in bundle.json. '
                     + ('Additional notices are included as supplied.' if extra else 'No additional notices were supplied.'))
    info = {'format': FORMAT, 'version': 1, 'entry': APP, 'program': PROGRAM,
            'module': module, 'native': native, 'assets': assets, 'programFormat': ir['format'],
            'additionalNotices': extra, 'notes': notes, 'files': sink.files}
    sink.add('README.txt', player_notes(info))
    check_portable(info)
    data = json.dumps(info, ensure_ascii=False, sort_keys=True, indent=2).encode('utf-8') + b'\n'
    check(len(data) <= MAX_MANIFEST, 'Excessive bundle metadata')
    (folder / MANIFEST).write_bytes(data)
    return info


def validate_inventory(info, members, open_file):
    """Verify without extracting the archive or executing package content."""
    check(info['format'] == FORMAT and info['version'] == 1
          and info['entry'] == APP and info['program'] == PROGRAM, 'Unexpected bundle layout')
    check_portable(info)
    files = info['files']
    check(MANIFEST not in files and set(files) | {MANIFEST} == set(members), 'Extra or missing package files')
    check(len(members) <= MAX_FILES + 1, 'Excessive file count')
    names = set()
    for name, record in files.items():
        key = checked_name(name).casefold()
        check(key not in names and key != MANIFEST, f'Ambiguous file name: {name}')
        names.add(key)
        check(members[name] == record['bytes'] and 0 < record['bytes'] <= MAX_FILE,
              f'File size mismatch: {name}')
        with open_file(name) as f:
            check(digest(f) == record['sha256'], f'SHA-256 mismatch: {name}')
    with open_file(PROGRAM) as f:
        ir = program(f.read())
    module = verify_program_files(ir, files, members, open_file)
    check(info['module'] == module, 'Shader selection mismatch')
    required = {APP, PROGRAM, 'README.txt'}
    check(info.get('programFormat', 'stereo-studio') == ir['format'], 'Bundle program type mismatch')
    if 'programFormat' in info:
        required.add('licenses/SPIRV-Reflect.txt')
    solver = info['native'].get('solver')
    if solver is not None:
        check(solver in ('none', 'builtin', 'module'), 'Unknown solver registration')
        check(not needs_solver(ir) or solver != 'none', 'Missing required solver provider')
        check((solver == 'module') == (SOLVER in files), 'Solver module selection mismatch')
        check((solver != 'none') == bool(info['native'].get('physx')), 'Missing solver provenance')
        omitted = info['native'].get('omittedDelayImports', [])
        if omitted:
            expected = sorted(RUNTIME[name] for name in info['native']['imports'][APP] if RUNTIME.get(name) in PHYSX)
            check(solver == 'builtin' and not needs_solver(ir) and omitted == expected,
                  'Invalid omitted solver dependencies')
        check(PHYSX.intersection(files) == (set() if solver == 'none' or omitted else PHYSX),
              'Wrong solver dependencies')
        if solver == 'module':
            required.add(SOLVER)
    notices = selected_notices(solver != 'none')
    required.update(f'licenses/{name}.txt' for name in (*notices, 'cgltf', 'ozz', 'fpng', 'SDL3',
                                                        'VMA', 'Vulkan-Headers', 'GLM', 'GLM-Sun'))
    required.update(info['additionalNotices'])
    required.update(info['native']['imports'])
    required.update(info['assets']['files'])
    required.update('authoring/' + name for name in asset_names(ir))
    for asset in info['assets']['files']:
        if asset in files and BUILTINS.get(files[asset]['sha256'], '').startswith('Grab3D'):
            required.update(('licenses/Grab3D.txt', 'licenses/Asset-credits.txt'))
    check(required.issubset(files), f'Missing required files: {sorted(required.difference(files))}')
    return info


def verify_program_files(ir, files, members, open_file):
    """Check shader and compute references for both native launch and player packages."""
    dest, module = pipeline(ir)
    stages = set()
    required = set()
    shader_documents = set()
    def templates(folder, aliases, fingerprint=None):
        doc = folder + '/templates.json'
        check(0 < members.get(doc, 0) <= 2 << 20, f'Missing or oversized shader templates: {doc}')
        shader_documents.add(doc)
        with open_file(doc) as f:
            keys, _ = template_data(f.read(), aliases, fingerprint)
        for stage, key in keys.items():
            name = folder + '/' + shader_blob(key)
            check(name in files and files[name]['sha256'] == key, f'Shader digest mismatch: {stage}')
            with open_file(name) as stream:
                check_spirv(stream, members[name], name)
            stages.add(name)

    if module:
        shader_manifest = dest + '/manifest.json'
        check(0 < members.get(shader_manifest, 0) < 65536, 'Missing or oversized shader manifest')
        shader_documents.add(shader_manifest)
        with open_file(shader_manifest) as f:
            templates(dest, *module_layout(ir['shading'], f.read()))
    if not compute_only(ir):
        templates('spv', builtins_layout(ir))
    modules = compute_modules(ir)
    blocks = compute_blocks(ir)
    for name, key in modules.items():
        check(name in files and files[name]['sha256'] == key, f'Missing or damaged compute module: {name}')
        with open_file(name) as stream:
            check_spirv(stream, members[name], name)
        stages.add(name)
    for name, (key, size) in blocks.items():
        check(name in files and files[name]['sha256'] == key and members[name] == size,
              f'Missing or damaged compute word file: {name}')
        required.add(name)
    # This directory is reserved for the two IR declarations. Asset and
    # notice lists in the package must never add an extra module or block.
    unreferenced = sorted(name for name in files if name.casefold().startswith('authoring/.studio/compute/')
                          and name not in modules and name not in blocks)
    check(not unreferenced, f'Undeclared compute files: {unreferenced}')
    required.update(stages | shader_documents)
    check(required.issubset(files), f'Missing required files: {sorted(required.difference(files))}')
    extra = sorted(name for name in files if name.casefold().endswith('.spv') and name not in stages)
    check(not extra, f'Undeclared SPIR-V stages: {extra}')
    reserved = ('spv/', 'authoring/.studio/pipelines/')
    extras = sorted(name for name in files if name.casefold().startswith(reserved)
                    and name not in stages and name not in shader_documents)
    check(not extras, f'Undeclared shader files: {extras}')
    return module


def verify(source):
    if source.is_dir():
        members = {}

        def walk(folder):
            for item in folder.iterdir():
                attrs = getattr(item.lstat(), 'st_file_attributes', 0)
                check(not item.is_symlink() and not attrs & stat.FILE_ATTRIBUTE_REPARSE_POINT,
                      f'Links are not allowed in a bundle: {item}')
                if item.is_dir():
                    walk(item)
                else:
                    check(item.is_file(), f'Invalid package member {item}')
                    members[item.relative_to(source).as_posix()] = item.stat().st_size
        walk(source)
        check(0 < members.get(MANIFEST, 0) <= MAX_MANIFEST, 'Missing or oversized bundle manifest')
        return validate_inventory(read_json((source / MANIFEST).read_bytes()), members,
                                  lambda name: (source / name).open('rb'))
    with zipfile.ZipFile(source) as archive:
        members = {}
        for item in archive.infolist():
            name = checked_name(item.filename)
            check(item.orig_filename == name and name not in members
                  and not item.flag_bits & 1 and not stat.S_ISLNK(item.external_attr >> 16),
                  f'Duplicate, encrypted or symlink ZIP member: {name}')
            members[name] = item.file_size
        check(0 < members.get(MANIFEST, 0) <= MAX_MANIFEST, 'Missing or oversized ZIP manifest')
        return validate_inventory(read_json(archive.read(MANIFEST)), members, archive.open)


def save_zip(folder, info, archive):
    # Explicit order, timestamp, platform and permissions make repeat builds
    # deterministic on a fixed Python/zlib toolchain. Keep UTF-8 member names.
    with zipfile.ZipFile(archive, 'x') as z:
        for name in sorted([MANIFEST, *info['files']]):
            item = zipfile.ZipInfo(name, date_time=(1980, 1, 1, 0, 0, 0))
            item.create_system = 0
            item.external_attr = 0x20
            item.compress_type = zipfile.ZIP_DEFLATED
            with (folder / name).open('rb') as f, z.open(item, 'w') as dst:
                shutil.copyfileobj(f, dst, CHUNK)


def build(out, ir, binary, work, sdk, crt=None, notices=()):
    out = out.absolute()
    check(not os.path.lexists(out), f'Output already exists: {out}')
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent, prefix='.bundle-') as path:
        scratch = Path(path)
        folder = scratch / 'package'
        folder.mkdir()
        result = stage(folder, ir, binary, work, sdk, crt, notices)
        publish = folder
        if out.suffix.lower() == '.zip':
            publish = scratch / 'package.zip'
            save_zip(folder, result, publish)
        check(verify(publish) == result, 'Bundle changed before publication')
        check(not os.path.lexists(out), f'Output appeared during build: {out}')
        publish.rename(out)
        return result


def sdk_for(binary):
    cache = binary.parent / 'CMakeCache.txt'
    if cache.is_file():
        for line in cache.read_text(encoding='utf-8').splitlines():
            if line.startswith('Vulkan_INCLUDE_DIR:PATH='):
                return Path(line.split('=', 1)[1]).parent
    if os.environ.get('VULKAN_SDK'):
        return Path(os.environ['VULKAN_SDK'])
    raise ValueError('Set VULKAN_SDK or --sdk to the SDK used for this player')


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('program', type=Path, nargs='?', help='Compiled *.ir.json')
    p.add_argument('--out', type=Path, help='New directory or .zip archive')
    p.add_argument('--verify', metavar='BUNDLE', type=Path, help='Check a directory or ZIP without executing it')
    p.add_argument('--work', type=Path, default=Path(os.getenv('FRAME_WORK', ROOT.parent / 'engine-work')))
    p.add_argument('--bin', type=Path, help='Existing release bin, defaults to WORK/build/studio/bin')
    p.add_argument('--sdk', type=Path, help='Vulkan SDK for version-matched headers and SDL notices')
    p.add_argument('--crt', type=Path, help='Optional authorized Redist x64/Microsoft.VC*.CRT directory')
    p.add_argument('--notice', action='append', type=Path, default=[], help='Additional UTF-8 .txt/.md license or credits')
    a = p.parse_args(argv)
    try:
        if a.verify:
            if a.program or a.out or a.bin or a.sdk or a.crt or a.notice:
                p.error('--verify takes only the bundle path')
            info = verify(a.verify)
        else:
            if not a.program or not a.out:
                p.error('supply PROGRAM --out PATH or --verify PATH')
            binary = a.bin or a.work / 'build/studio/bin'
            info = build(a.out, a.program, binary, a.work, a.sdk or sdk_for(binary), a.crt, a.notice)
        size = sum(f['bytes'] for f in info['files'].values())
        print(f"verified payload={len(info['files'])} bytes={size} module={info['module'] or 'default'}")
        if info['assets']['unrecognized']:
            print('Review asset rights: ' + ', '.join(info['assets']['unrecognized']), file=sys.stderr)
        if any(CRT.fullmatch(x) for x in info['native']['external']):
            print('Requires external Microsoft Visual C++ v14 x64 runtime.')
        return 0
    except (OSError, ValueError, TypeError, KeyError, IndexError, AttributeError, RecursionError,
            RuntimeError, EOFError, struct.error, zipfile.BadZipFile, zlib.error) as exc:
        print(f'Bundle failed: {exc}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
