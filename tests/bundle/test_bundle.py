"""CPU-only bundle checks. Real player integration is in relocate.py."""
import copy
import io
import json
import os
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import unittest
import warnings
import zipfile
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import scene_inventory
import bundle as b
import physx_lock
import workloads

WORK = Path(os.getenv('FRAME_WORK', ROOT.parent / 'engine-work'))
BINARY = Path(os.getenv('STUDIO_BUNDLE_BIN', WORK / 'build/studio/bin'))


def package(aliases):
    entries, files = {}, {}
    for alias, (entry, stage) in aliases.items():
        code = b'\x03\x02\x23\x07' + bytes(16) + alias.encode('ascii').ljust(64, b'\0')
        key = b.digest(io.BytesIO(code))
        files[b.shader_blob(key)] = code
        entries[alias] = dict(module=key, stage=stage, entry=entry, args=[], constants=[])
    files['templates.json'] = json.dumps(dict(version=1, entries=entries, streams={})).encode()
    return files


def install(folder, aliases):
    for name, raw in package(aliases).items():
        path = folder / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(raw)


def binary(folder, alias):
    entries = json.loads((folder / 'templates.json').read_bytes())['entries']
    return folder / b.shader_blob(entries[alias]['module'])


class Files(unittest.TestCase):
    def setUp(self):
        scratch = WORK / 'bundle'
        scratch.mkdir(exist_ok=True, parents=True)
        self.tmp = tempfile.TemporaryDirectory(dir=scratch, prefix='作品 测试-')
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.src = self.root / '临时 来源'
        self.src.mkdir()
        self.sink = b.Sink(self.root / 'output')

    def test_solver_demand(self):
        inactive = {'physics': {'table': {}, 'pad': {'enabled': False}, 'fluid': {'enabled': False}},
                    'instances': [{'mass': 0}], 'forces': []}
        self.assertFalse(b.needs_solver({'world': inactive}))
        for world in ({'physics': {'prop': {}}}, {'physics': {'hand': {}}},
                      {'physics': {'pad': {'enabled': True}}}, {'physics': {'fluid': {'enabled': True}}},
                      {'instances': [{'mass': 0}, {'mass': 0.01}]}, {'forces': [{}]}):
            with self.subTest(world=world):
                self.assertTrue(b.needs_solver({'world': world}))
                self.assertFalse(b.needs_solver({'format': 'studio-compute', 'world': world}))

    def test_bad_names(self):
        for name in ('', '..', '../secret', 'x/../y', '/a', 'a//b', 'f/.', './img.png',
                     'c:/abc', 'D:abc', r'\\share\x', 'x\\a', 'a\0b', 'name. ', 'nul.png',
                     'aux:stream', 'LPT¹.obj', 'x/COM1.txt', 'x/a:b', 'win./foo', 'x/con .glb'):
            with self.subTest(name=name), self.assertRaises(ValueError):
                b.checked_name(name)
        self.sink.add('folder/path.png', b'123')
        with self.assertRaisesRegex(ValueError, 'Duplicate'):
            self.sink.add('Folder/Path.PNG', b'456')

    def test_duplicate_ir_key_or_absolute_source(self):
        with self.assertRaisesRegex(ValueError, 'Duplicate'):
            b.read_json(b'{"x":1,"x":2}')
        for value in ('C:/windows/project', r'\\network\file', 'file:///source', '/home/bob'):
            with self.assertRaisesRegex(ValueError, 'Absolute'):
                b.check_portable({'nested': [False, {'anything': value}]})
        with self.assertRaisesRegex(ValueError, 'Non-finite'):
            b.check_portable({'value': float('inf')})

    def test_reference_order_and_default(self):
        ir = {'cast': {'roles': [
            {'skeleton': {'asset': '人物.glb', 'sources': [{'asset': '动作.gltf'}]}},
            {'skeleton': {'asset': '人物.glb'}},
        ]}}
        self.assertEqual(b.asset_names(ir), {'assets/characters/studio.glb': True,
                                           '人物.glb': True, '动作.gltf': False})
        with self.assertRaises(ValueError):
            b.asset_names({'skeleton': {'asset': '../../secret.glb'}})

    def test_resource_graph(self):
        base = self.src / '资源'
        base.mkdir()
        (base / 'anim.gltf').write_text(json.dumps({
            'buffers': [{'uri': 'text%20data.bin'}, {'uri': 'data:application/octet-stream;base64,AQ=='}],
            'images': [{'uri': '颜色.png'}, {'bufferView': 0}],
        }), encoding='utf-8')
        (base / 'anim.face.json').write_bytes(b'{}')
        (base / 'text data.bin').write_bytes(b'abcd')
        (base / '颜色.png').write_bytes(b'png')
        doc = b'{"buffers":[{"uri":"text%20data.bin"}]} '
        data = struct.pack('<4sIII4s', b'glTF', 2, len(doc) + 20, len(doc), b'JSON') + doc
        (base / 'cast.glb').write_bytes(data)
        (base / 'cast.face.json').write_bytes(b'{}')
        (base / 'unused.png').write_bytes(b'ignored')
        ir = {'skeleton': {'asset': '资源/cast.glb', 'sources': [{'asset': '资源/anim.gltf'}]}}
        info = b.gather_assets(self.sink, ir, [self.root, self.src])
        names = {Path(name).name for name in info['files']}
        self.assertEqual(names, {'anim.gltf', 'cast.glb', 'cast.face.json', 'text data.bin', '颜色.png'})
        self.assertEqual(len(info['unrecognized']), 5)
        self.assertNotIn('licenses/Grab3D.txt', self.sink.files)

    def test_avatar_override_keeps_motion_roles_and_external_files(self):
        override = self.src / 'new'
        override.mkdir()
        lead = override / 'lead.gltf'
        lead.write_bytes(b'{"buffers":[{"uri":"mesh.bin"}]}')
        (override / 'mesh.bin').write_bytes(b'mesh')
        (override / 'lead.face.json').write_bytes(b'{}')
        for name in ('actor.gltf', 'take.gltf'):
            (self.src / name).write_bytes(b'{}')
        ir = {'skeleton': {'asset':'absent.gltf', 'sources':[{'asset':'take.gltf'}]},
              'cast': {'roles':[{'skeleton':{'asset':'actor.gltf'}}]}}
        selection = ('overrides/avatar/lead.gltf', lead)
        info = b.gather_assets(self.sink, ir, [self.src], avatar=selection)
        self.assertEqual(set(info['files']), {'authoring/actor.gltf', 'authoring/take.gltf',
                         'authoring/overrides/avatar/lead.gltf', 'authoring/overrides/avatar/lead.face.json',
                         'authoring/overrides/avatar/mesh.bin'})
        lead.write_bytes(b'{"buffers":[{"uri":"../mesh.bin"}]}')
        with self.assertRaisesRegex(ValueError, 'Unsafe Windows path'):
            b.gather_assets(b.Sink(self.root / 'outside'), ir, [self.src], avatar=selection)

    def test_no_network_escape_or_executable_resource(self):
        path = self.src / 'model.gltf'
        for uri in ('https://example.invalid/x.png', 'data:text/plain,x', 'file:///abc.bin',
                    '%2e%2e/secret.bin', 'D%3A%2Fprivate.png', 'nul.png', 'x%00y.jpg',
                    'thing.pdb', 'lib.dll', 'script.py', 'a%5cb.bin'):
            path.write_text(json.dumps({'buffers': [{'uri': uri}]}), encoding='utf-8')
            with self.subTest(uri=uri), self.assertRaises(ValueError):
                list(b.local_resources(path))

    def test_resource_symlink(self):
        outside = self.root / 'outside.bin'
        outside.write_bytes(b'private')
        try:
            (self.src / 'unsafe.bin').symlink_to(outside)
        except OSError:
            self.skipTest('Host cannot create symlinks')
        with self.assertRaisesRegex(ValueError, 'leaves'):
            b.local(self.src, 'unsafe.bin')

    def test_stale_shader_and_hash(self):
        module = 'f' * 64
        code = b'\x03\x02\x23\x07' + bytes(16)
        (self.src / 'spv').mkdir()
        folder = self.src / '.studio/pipelines' / module
        folder.mkdir(parents=True)
        install(folder, b.GPU['scene'])
        meta = {'module': module, 'rendererABI': min(b.READABLE_ABIS) - 1, 'version': 2,
                'contract': [['x', 2]], 'templates': '0' * 64}
        ir = {'shading': {'version': 1, 'module': module, 'params': [{'name': 'x', 'width': 3}]}}
        for i, msg in enumerate(('ABI', 'layout', 'digest')):
            with self.subTest(case=msg):
                (folder / 'manifest.json').write_text(json.dumps(meta), encoding='utf-8')
                with self.assertRaisesRegex(ValueError, msg):
                    b.gather_shaders(b.Sink(self.root / str(i)), ir, self.src, self.src)
            if i == 0:
                meta['rendererABI'] = b.ABI
            if i == 1:
                meta['contract'][0][1] = 3

    def dynamic_module(self):
        module = 'd' * 64
        directory = self.src / '.studio/pipelines' / module
        directory.mkdir(parents=True)
        (self.src / 'spv').mkdir()
        code = b'\x03\x02\x23\x07' + bytes(16)
        install(self.src / 'spv', {**b.GPU['scene'], **b.GPU['native']})
        filters = {
            'getMask': {'name': 'getMask', 'inputs': ['linear'], 'output': 'mask', 'divisor': 4},
            'field': {'name': 'field', 'inputs': ['mask'], 'output': 'field', 'divisor': 2},
            'finish': {'name': 'finish', 'inputs': ['linear', 'field'], 'output': 'linear', 'divisor': 1},
        }
        install(directory, {**b.GPU['scene'], **{'filter_'+name: ['filter_'+name, 'fragment'] for name in filters}})
        (directory / 'filter_other.spv').write_bytes(code)
        (directory / 'shader.slang').write_bytes(b'unrelated')
        shading = {'version': 1, 'module': module, 'params': [], 'filters': filters}
        manifest = {'module': module, 'rendererABI': b.ABI, 'version': 2, 'filters': copy.deepcopy(filters),
                    'contract': [], 'templates': b.sha(directory / 'templates.json')}
        (directory / 'manifest.json').write_text(json.dumps(manifest), encoding='utf-8')
        return {'shading': shading}, directory, manifest

    def test_surface_abi_compatibility(self):
        ir, _, manifest = self.dynamic_module()
        manifest['gpuLayout'] = '0'*64
        with self.assertRaisesRegex(ValueError, 'GPU layout'):
            b.module_layout(ir['shading'], json.dumps(manifest).encode())
        manifest['gpuLayout'] = b.GPU['digest']
        b.module_layout(ir['shading'], json.dumps(manifest).encode())
        del manifest['gpuLayout']
        for abi in (3, 4):
            manifest['rendererABI'] = abi
            b.module_layout(ir['shading'], json.dumps(manifest).encode())
        for abi in (2, 5, 3.5, True, None):
            manifest['rendererABI'] = abi
            with self.assertRaisesRegex(ValueError, 'ABI'):
                b.module_layout(ir['shading'], json.dumps(manifest).encode())

    def test_dynamic_pipeline_collects_only_declared_stages(self):
        ir, directory, manifest = self.dynamic_module()
        b.gather_shaders(self.sink, ir, self.src, self.src)
        dest, module = b.pipeline(ir)
        self.assertEqual(module, manifest['module'])
        entries = json.loads((directory / 'templates.json').read_bytes())['entries']
        fixed = {binary(self.src / 'spv', name).relative_to(self.src).as_posix()
                 for name in ('integrateExposure', 'shadowCutoutVertex', 'shadowCutoutDepth')}
        self.assertEqual(set(self.sink.files), {*fixed, 'spv/templates.json', dest + '/manifest.json',
                                              dest + '/templates.json',
                                              *(dest+'/'+b.shader_blob(k['module']) for k in entries.values())})
        for shader in entries.values():
            key = shader['module']
            self.assertEqual(self.sink.files[dest+'/'+b.shader_blob(key)]['sha256'], key)
        binary(directory, 'filter_field').write_bytes(b'\x03\x02\x23\x07' + bytes(16))
        with self.assertRaisesRegex(ValueError, 'digest mismatch: filter_field'):
            b.gather_shaders(b.Sink(self.root / 'damaged'), ir, self.src, self.src)

    def test_only_referenced_compute_modules_travel_with_the_program(self):
        ir, _, _ = self.dynamic_module()
        folder = self.src / '.studio/compute'
        folder.mkdir(parents=True, exist_ok=True)
        code = b'\x03\x02\x23\x07'+bytes(16)
        key = b.digest(io.BytesIO(code))
        node = dict(op='kernel', module=key)
        ir['compute'] = dict(version=1, steps=[node, dict(op='copy'), node])
        file = folder / (key+'.spv')
        file.write_bytes(code)
        (folder / 'unrelated.spv').write_bytes(b'ignore')
        b.gather_shaders(self.sink, ir, self.src, self.src)
        self.assertEqual([p for p in self.sink.files if '/compute/' in p],
                         [f'authoring/.studio/compute/{key}.spv'])
        file.write_bytes(code+b'1234')
        with self.assertRaisesRegex(ValueError, 'digest mismatch'):
            b.gather_shaders(b.Sink(self.root / 'damaged'), ir, self.src, self.src)
        file.unlink()
        with self.assertRaises(FileNotFoundError):
            b.gather_shaders(b.Sink(self.root / 'missing'), ir, self.src, self.src)
        for bad in ('../unrelated', 'a'*63, 'Z'*64, 123, None):
            node['module'] = bad
            with self.assertRaisesRegex(ValueError, 'Invalid compute module'):
                b.compute_modules(ir)
        with self.assertRaisesRegex(ValueError, 'non-kernel'):
            b.compute_modules({'compute': dict(version=1, steps=[dict(op='fill', module=key)])})

    def test_pressure_stage_is_conditional_and_uses_the_native_binary(self):
        ir, cold, _ = self.dynamic_module()
        source = binary(self.src / 'spv', 'skinPressure')
        code = source.read_bytes()
        relative = source.relative_to(self.src).as_posix()
        (cold / '.studio/renderer' / source.name).write_bytes(b'not a native shader')
        source.write_bytes(b'not valid either')
        b.gather_shaders(self.sink, ir, self.src, self.src)
        self.assertNotIn(relative, self.sink.files)
        ir['world'] = {'physics': {'hand': {'pressure': {}}, 'prop': {}}}
        with self.assertRaisesRegex(ValueError, 'Invalid SPIR-V'):
            b.gather_shaders(b.Sink(self.root / 'bad'), ir, self.src, self.src)
        source.unlink()
        with self.assertRaisesRegex(FileNotFoundError, source.name):
            b.gather_shaders(b.Sink(self.root / 'missing'), ir, self.src, self.src)
        source.write_bytes(code)
        for i, value in enumerate(({}, {'strength': 0}, {'preload': .00138})):
            ir['world']['physics']['hand']['pressure'] = value
            sink = b.Sink(self.root / f'pressure-{i}')
            b.gather_shaders(sink, ir, self.src, self.src)
            self.assertEqual(sink.files[relative]['sha256'], b.sha(source))
            self.assertEqual(set(sink.files) - set(self.sink.files), {relative})
        ir['world']['physics']['hand']['pressure'] = None
        with self.assertRaisesRegex(ValueError, 'pressure object'):
            b.native_stages(ir)

    def sample_program(self):
        code = b'\x03\x02\x23\x07' + bytes(16)
        key = b.digest(io.BytesIO(code))
        stream = dict(source='physics.rigid', format='pose.transform.v1', name='body', headerRecords=2)
        transform = dict(name='sampling', entry='main', threads=64, module=key, streams=[stream])
        scene = dict(format='stereo-studio', version=1, views=['left', 'right'],
                     contract=dict(major=1, minor=0, presentation=1), presentation=dict(transform=transform))
        return scene, key, code

    def test_presentation_contract(self):
        scene, _, _ = self.sample_program()

        def parse(ir):
            return b.program(json.dumps(ir).encode())

        plain = dict(format='stereo-studio', version=1, views=['left', 'right'])
        self.assertEqual(parse(plain), plain)
        runtime = dict(runtime={}, contract=dict(major=1, minor=0, startup=1))
        self.assertEqual(parse(plain | runtime), plain | runtime)
        for startup in (False, True):
            ir = copy.deepcopy(scene)
            if startup:
                ir['runtime'] = {}
                ir['contract']['startup'] = 1
            self.assertEqual(parse(ir), ir)
            ir['presentation'] = {}
            self.assertEqual(b.compute_modules(parse(ir)), {})
            for field in ir['contract']:
                for value in (None, 2, False, True, 1.0):
                    edited = copy.deepcopy(ir)
                    if value is None:
                        del edited['contract'][field]
                    else:
                        edited['contract'][field] = value
                    with self.subTest(edited=edited), self.assertRaisesRegex(ValueError, 'contract'):
                        parse(edited)
        for edit in ({'presentation': {}}, {'runtime': {}}, {'contract': scene['contract']},
                     {'runtime': {}, 'contract': dict(major=1, minor=0)},
                     {'contract': dict(major=1, minor=0, startup=1)}):
            with self.subTest(edit=edit), self.assertRaisesRegex(ValueError, 'contract'):
                parse(plain | edit)
        for value in (None, [], {'other': {}}, {'transform': None}, {'transform': {}}):
            with self.subTest(presentation=value), self.assertRaisesRegex(ValueError, 'presentation'):
                parse(scene | {'presentation': value})
        with self.assertRaisesRegex(ValueError, 'scene'):
            parse(scene | {'format': 'studio-compute', 'compute': {}})

    def test_presentation_modules_share_the_compute_store(self):
        scene, key, code = self.sample_program()
        folder = self.src / '.studio/compute'
        folder.mkdir(parents=True)
        file = folder / (key + '.spv')
        file.write_bytes(code)
        other = code + bytes(4)
        second = b.digest(io.BytesIO(other))
        (folder / (second + '.spv')).write_bytes(other)
        for i, ref in enumerate((None, key, second)):
            if ref:
                scene['compute'] = dict(version=1, steps=[dict(op='kernel', module=ref)])
            expected = {f'authoring/.studio/compute/{h}.spv': h for h in (key, ref) if h}
            sink = b.Sink(self.root / f'out-{i}')
            b.gather_compute(sink, scene, self.src)
            self.assertEqual({k: r['sha256'] for k, r in sink.files.items()}, expected)
            files = workloads.shader_files(self.src / 'scene.ir.json', scene, {})
            self.assertEqual({'authoring/' + k.as_posix(): b.sha(v) for k, v in files.items()}, expected)
        file.write_bytes(other)
        with self.assertRaisesRegex(ValueError, 'digest mismatch'):
            b.gather_compute(self.sink, scene, self.src)
        file.unlink()
        with self.assertRaises(FileNotFoundError):
            b.gather_compute(b.Sink(self.root / 'missing'), scene, self.src)
        for bad in (None, key.upper(), key[:63], key + '/', 1):
            scene['presentation']['transform']['module'] = bad
            with self.subTest(key=bad), self.assertRaisesRegex(ValueError, 'digest'):
                b.compute_modules(scene)

    def test_presentation_rejects_invalid_spirv_even_with_matching_digest(self):
        scene, _, _ = self.sample_program()
        data = bytes(20)
        key = b.digest(io.BytesIO(data))
        scene['presentation']['transform']['module'] = key
        folder = self.src / '.studio/compute'
        folder.mkdir(parents=True)
        (folder / (key+'.spv')).write_bytes(data)
        with self.assertRaisesRegex(ValueError, 'Invalid SPIR-V'):
            b.gather_compute(self.sink, scene, self.src)
        _, files, verify = self.inventory(scene)
        files[f'authoring/.studio/compute/{key}.spv'] = data
        with self.assertRaisesRegex(ValueError, 'Invalid SPIR-V'):
            verify()

    def inventory(self, ir):
        # Rebuild the file hashes after each mutation. This exercises the
        # structural checks rather than failing on an earlier digest error.
        empty = {'files': [], 'imports': []}
        info = dict(format=b.FORMAT, version=1, entry=b.APP, program=b.PROGRAM,
                    module=None, native=empty, assets=empty, additionalNotices=[])
        code = b'\x03\x02\x23\x07' + bytes(16)
        data = {'spv/'+name: raw for name, raw in package(b.builtins_layout(ir)).items()}
        data.update({f'licenses/{name}.txt': b'x' for name in
                     (*b.NOTICES, 'cgltf', 'ozz', 'fpng', 'SDL3', 'VMA', 'Vulkan-Headers', 'GLM', 'GLM-Sun')})
        data.update({b.APP: b'x', 'README.txt': b'x', 'authoring/assets/characters/studio.glb': b'x'})
        def verify():
            data[b.PROGRAM] = json.dumps(ir).encode('utf8')
            info['files'] = {k: dict(bytes=len(v), sha256=b.digest(io.BytesIO(v))) for k, v in data.items()}
            members = {k:len(v) for k, v in data.items()}
            members[b.MANIFEST] = 1
            return b.validate_inventory(info, members, lambda name: io.BytesIO(data[name]))
        return info, data, verify

    def test_presentation_inventory(self):
        scene, key, code = self.sample_program()
        info, data, verify = self.inventory(scene)
        path = f'authoring/.studio/compute/{key}.spv'
        with self.assertRaisesRegex(ValueError, 'Missing or damaged compute'):
            verify()
        data[path] = code
        self.assertEqual(verify(), info)
        data[path] += bytes(4)
        with self.assertRaisesRegex(ValueError, 'Missing or damaged compute'):
            verify()
        data[path] = code
        scene['presentation'] = {}
        with self.assertRaisesRegex(ValueError, 'Undeclared compute'):
            verify()
        info['additionalNotices'].append(path)
        with self.assertRaisesRegex(ValueError, 'Undeclared compute'):
            verify()
        info['additionalNotices'].clear()
        del data[path]
        self.assertEqual(verify(), info)
        loose = 'authoring/loose.spv'
        data[loose] = code
        info['assets']['files'].append(loose)
        with self.assertRaisesRegex(ValueError, 'Undeclared SPIR-V'):
            verify()
        info['assets']['files'].clear()
        del data[loose]
        del scene['contract']['presentation']
        with self.assertRaisesRegex(ValueError, 'contract'):
            verify()

    def test_pressure_inventory_independent_of_the_build_tree(self):
        ir = {'format': 'stereo-studio', 'version': 1, 'views': ['left', 'right'],
              'world': {'physics': {'hand': {'pressure': {}}, 'prop': {}}}}
        info, data, verify = self.inventory(ir)
        manifest = json.loads(data['spv/templates.json'])
        relative = 'spv/'+b.shader_blob(manifest['entries']['skinPressure']['module'])
        code = data.pop(relative)
        with self.assertRaisesRegex(ValueError, 'digest mismatch: skinPressure'):
            verify()
        data[relative] = b'bad'
        with self.assertRaisesRegex(ValueError, 'digest mismatch: skinPressure'):
            verify()
        data[relative] = code
        self.assertEqual(verify(), info)
        data['spv/filter_unused.spv'] = code
        with self.assertRaisesRegex(ValueError, 'Undeclared SPIR-V'):
            verify()
        del data['spv/filter_unused.spv']
        del ir['world']['physics']['hand']['pressure']
        with self.assertRaisesRegex(ValueError, 'Unexpected shader entries.*skinPressure'):
            verify()
        del data[relative]
        del manifest['entries']['skinPressure']
        data['spv/templates.json'] = json.dumps(manifest).encode()
        self.assertEqual(verify(), info)
        key = b.digest(io.BytesIO(code))
        ir['compute'] = dict(version=1, steps=[dict(op='kernel', module=key)])
        name = f'authoring/.studio/compute/{key}.spv'
        with self.assertRaisesRegex(ValueError, 'Missing or damaged compute'):
            verify()
        data[name] = code
        self.assertEqual(verify(), info)
        # Rehashing the inventory alone cannot replace a module named by the IR.
        data[name] = code+bytes(4)
        with self.assertRaisesRegex(ValueError, 'Missing or damaged compute'):
            verify()

    def test_dynamic_contract_and_legacy(self):
        ir, _, manifest = self.dynamic_module()
        shading = ir['shading']
        with self.assertRaisesRegex(ValueError, 'Undeclared'):
            b.pipeline({**ir, 'nodes': [{'op': 'filter', 'kernel': 'missing'}]})
        for field, value in [('divisor', 3), ('divisor', True), ('inputs', ['mask', 'image']),
                             ('inputs', []), ('inputs', ['mask'] * 4),
                             ('inputs', 'mask'), ('name', '../bad'), ('output', 'foo')]:
            a, m = copy.deepcopy(shading), copy.deepcopy(manifest)
            for record in (a, m):
                record['filters']['field'][field] = value
            with self.subTest(field=field, value=value), self.assertRaisesRegex(ValueError, 'filter'):
                b.module_layout(a, json.dumps(m))
        for names in (['a' * 49], ['9wrong'], ['../dot'], [f'pass{x}' for x in range(17)]):
            a, m = copy.deepcopy(shading), copy.deepcopy(manifest)
            for record in (a, m):
                record['filters'] = {name: dict(shading['filters']['field'], name=name) for name in names}
            with self.subTest(names=names), self.assertRaisesRegex(ValueError, 'filter'):
                b.module_layout(a, json.dumps(m))
        altered = copy.deepcopy(manifest)
        altered['filters']['getMask']['divisor'] = 1
        with self.assertRaisesRegex(ValueError, 'filters differ'):
            b.module_layout(shading, json.dumps(altered))
        for record in (manifest, shading):
            record['filters']['FIELD'] = dict(record['filters']['field'], name='FIELD')
        with self.assertRaisesRegex(ValueError, 'Ambiguous'):
            b.module_layout(shading, json.dumps(manifest))
        del manifest['filters']
        with self.assertRaisesRegex(ValueError, 'filters differ'):
            b.module_layout(shading, json.dumps(manifest))
        del shading['filters']
        aliases, key = b.module_layout(shading, json.dumps(manifest))
        self.assertEqual(set(aliases), set(b.STAGES))
        self.assertEqual(key, manifest['templates'])
        data = package({**aliases, 'filter_extra': ['filter_extra', 'fragment']})['templates.json']
        with self.assertRaisesRegex(ValueError, 'Unexpected shader entries'):
            b.template_data(data, aliases)

    def test_no_overwrite_and_atomic_failure(self):
        target = self.root / 'works.zip'
        fake = self.root / 'bad.ir.json'
        fake.write_text('{}', encoding='utf-8')
        with self.assertRaises(KeyError):
            b.build(target, fake, self.src, self.root, self.src)
        self.assertFalse(target.exists())
        self.assertFalse(list(self.root.glob('.bundle-*')))
        target.write_bytes(b'original')
        with self.assertRaisesRegex(ValueError, 'already exists'):
            b.build(target, fake, self.src, self.root, self.src)
        self.assertEqual(target.read_bytes(), b'original')

    def test_hostile_zip(self):
        for i, name in enumerate(('../next', 'x\\a', 'Z:/a', 'LPT1.txt', 'duplicate', 'link')):
            path = self.root / f'{i}.zip'
            with zipfile.ZipFile(path, 'x') as z, warnings.catch_warnings():
                warnings.simplefilter('ignore', UserWarning)
                if name == 'duplicate':
                    z.writestr(name, b'first')
                entry = zipfile.ZipInfo(name)
                if name == 'link':
                    entry.external_attr = (stat.S_IFLNK | 0o777) << 16
                z.writestr(entry, b'bad')
            if '\\' in name:
                # Windows ZipInfo normalizes separators during construction.
                # Exercise a real backslash in both ZIP filename records.
                path.write_bytes(path.read_bytes().replace(b'x/a', b'x\\a'))
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, 'Unsafe|Duplicate'):
                b.verify(path)

    @unittest.skipUnless((BINARY / b.APP).is_file(), 'Build studio.exe first')
    def test_native_closure_and_parity_lock(self):
        sdk = b.sdk_for(BINARY)
        present = (BINARY / b.SOLVER).is_file() or 'physx_64.dll' in b.imports(BINARY / b.APP)
        with mock.patch.object(physx_lock, 'baseline', 'bogus'):
            with self.assertRaisesRegex(ValueError, 'PhysX-Vulkan' if present else 'Missing required solver'):
                b.gather_native(self.sink, BINARY, WORK, sdk, None)
        real = b.imports
        with mock.patch.object(b, 'imports', side_effect=lambda p: real(p) + ['debug-helper.dll']):
            with self.assertRaisesRegex(ValueError, 'debug-helper'):
                b.gather_native(b.Sink(self.root / 'other'), BINARY, WORK, sdk, None)

    @unittest.skipUnless((BINARY / b.APP).is_file(), 'Build studio.exe first')
    def test_actual_default_player(self):
        out = self.root / '默认 主角'
        physical = (BINARY / b.SOLVER).is_file() or 'physx_64.dll' in b.imports(BINARY / b.APP)
        program = 'relay' if physical else 'late-train'
        info = b.build(out, ROOT / f'creation/{program}.ir.json', BINARY, WORK, b.sdk_for(BINARY))
        if physical:
            self.assertEqual(info['native']['physx'], {
                'branch': 'main', 'base': physx_lock.baseline,
                'commit': physx_lock.baseline, 'patches': []})
        else:
            self.assertFalse(b.PHYSX.intersection(info['files']))
            self.assertIsNone(info['native']['physx'])
        self.assertIsNone(info['module'])
        self.assertEqual(info['assets']['unrecognized'], [])
        models = {'authoring/assets/characters/studio.face.json', 'authoring/assets/characters/studio.glb'}
        if physical:
            self.assertEqual(info['assets']['files'], sorted(models))
        else:
            self.assertTrue(models.issubset(info['assets']['files']))
        declared = set(json.loads((ROOT / 'shaders/entries.json').read_bytes()))
        self.assertEqual(set(b.STAGES), declared)
        templates = json.loads((out / 'spv/templates.json').read_bytes())['entries']
        self.assertEqual(set(templates), declared | {'integrateExposure', 'shadowCutoutVertex', 'shadowCutoutDepth'})
        self.assertEqual({p.stem for p in (out / 'spv/.studio/renderer').glob('*.spv')},
                         {s['module'] for s in templates.values()})
        self.assertNotIn('openxr_loader.dll', info['files'])
        self.assertIn('vulkan-1.dll', info['native']['external'])
        self.assertIn('licenses/Grab3D.txt', info['files'])
        self.assertIn('--no-capture', (out / 'README.txt').read_text(encoding='utf-8'))
        self.assertEqual(info, b.verify(out))
        standalone = self.root / '离线 核验.py'
        shutil.copyfile(ROOT / 'tools/bundle.py', standalone)
        proc = subprocess.run([sys.executable, '-I', '-B', '-X', 'utf8', standalone, '--verify', out],
                              cwd=self.root, capture_output=True, timeout=20)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        extra = out / 'sdk.pdb'
        extra.write_bytes(b'unexpected')
        with self.assertRaisesRegex(ValueError, 'Extra'):
            b.verify(out)
        extra.unlink()
        spv = binary(out / 'spv', 'skin')
        data = bytearray(spv.read_bytes())
        data[-1] ^= 1
        spv.write_bytes(data)
        with self.assertRaisesRegex(ValueError, 'SHA-256'):
            b.verify(out)

    def test_no_flat_or_unreferenced_modules_in_player(self):
        root = self.root/'player'
        install(root/'spv', {**b.GPU['scene'], **b.GPU['native']})
        (root/b.APP).write_bytes(b'studio')
        self.assertEqual(set(scene_inventory.player(root)['entries']), set(b.GPU['scene']) | set(b.GPU['native']))
        source = binary(root/'spv', 'skin')
        for file in (root/'spv/skin.spv', root/'spv/skin.SPV', root/'orphan.spv',
                     source.with_name('0'*64+'.spv'), root/'spv/.studio/compute'/source.name):
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_bytes(source.read_bytes())
            with self.subTest(path=file), self.assertRaisesRegex(ValueError, 'Unexpected shader|Unreferenced'):
                scene_inventory.player(root)
            file.unlink()
        source.unlink()
        with self.assertRaisesRegex(ValueError, 'missing player'):
            scene_inventory.player(root)

    def test_all_compiled_works(self):
        programs = [*ROOT.glob('creation/*.ir.json'), *ROOT.glob('authoring/*.ir.json')]
        self.assertGreaterEqual(len(programs), 2)
        for file in programs:
            with self.subTest(file=file.name):
                ir = b.program(file.read_bytes())
                self.assertTrue(b.asset_names(ir))
                b.pipeline(ir)


if __name__ == '__main__':
    unittest.main()
