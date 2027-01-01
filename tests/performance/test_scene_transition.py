"""Negative controls for the one-time renderer package comparison."""
from copy import deepcopy
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]/'tools/performance'))
import scene_measure as measure
import scene_modules as modules
import scene_replay as replay


def fixture(*, entry='main', group=1, binding=2, constant=3, slot=4):
    # Minimal instruction streams for testing comparison and error boundaries.
    # They are never submitted to a device.
    text = entry.encode().ljust((len(entry)+4)//4*4, b'\0')
    operands = struct.unpack(f'<{len(text)//4}I', text)
    stream = [0x07230203, 0x10500, 0, 10, 0]
    for opcode, args in ((15, (4, 2, *operands, slot)), (5, (slot, 0x00786574)), (71, (slot, 34, group)),
                         (71, (slot, 33, binding)), (43, (1, 6, constant))):
        stream.extend([(len(args)+1) << 16 | opcode, *args])
    return struct.pack(f'<{len(stream)}I', *stream)


class TransitionTests(unittest.TestCase):
    def test_optional_cutout_pair_is_locked(self):
        original = dict(entries={'shadowDepth': {}}, streams={})
        self.assertEqual(modules.native_additions(original), set())
        for field, names in (('entries', ['shadowCutoutDepth']), ('streams', ['shadowCutoutVertex']),
                             ('entries', modules.CUTOUT)):
            changed = deepcopy(original)
            changed[field].update({k: {'module': '0'*64} for k in names})
            with self.subTest(names=names), self.assertRaisesRegex(ValueError, 'cutout'):
                modules.native_additions(changed)

    def test_descriptor_change_is_exact(self):
        spec = dict(stage='fragment', entry='shade', args=[dict(name='tex', binding=22)])
        old = fixture()
        after = dict(entry='shade', group=0, binding=22)
        proof = modules.compare_stage(old, fixture(**after), spec)
        self.assertEqual(proof['set1To0'], [[2, 22]])
        for change in (dict(group=1), dict(binding=21), dict(constant=4), dict(entry='other'), dict(slot=3)):
            with self.subTest(change=change), self.assertRaises(ValueError):
                modules.compare_stage(old, fixture(**(after | change)), spec)
        new = fixture(**after)
        for code in (new[:-1], new+b'\0\0\0\0', bytes(16), bytes(20)):
            with self.assertRaises(ValueError):
                modules.compare_stage(old, code, spec)
        with self.assertRaisesRegex(ValueError, 'descriptors differ'):
            modules.compare_stage(old, new, dict(spec, args=[]))
        with self.assertRaisesRegex(ValueError, 'descriptors differ'):
            modules.compare_stage(old, new, dict(spec, args=[dict(name='other', binding=22)]))
        with self.assertRaisesRegex(ValueError, 'not empty'):
            modules.empty_fragment(new)

    def test_solver_wrapper_is_the_only_permitted_substitution(self):
        a = {'studio.exe': '1'*64, 'studio_physx.dll': '2'*64, 'SDL3.dll': '3'*64, 'spv/p.spv': '4'*64}
        c = {**a, 'studio.exe': '5'*64, 'studio_physx.dll': '6'*64, 'spv/templates.json': '7'*64}
        self.assertEqual(replay.library_control(a,c), {**c, 'studio_physx.dll': '2'*64})
        for bad in (a, {**c, 'SDL3.dll':'0'*64}, {**c, 'extra.dll':'0'*64}, {'studio.exe':'0'*64}):
            with self.assertRaises(ValueError):
                replay.library_control(a,bad)

    def test_all_versions_and_replays_required(self):
        regular = measure.trial_order(4,False)
        reverse = measure.trial_order(4,True)
        self.assertEqual(len(regular), len(replay.CASES)*(2+3*4))
        self.assertEqual(regular[14:17], reverse[14:17][::-1])
        with self.assertRaises(ValueError):
            measure.trial_order(2,False)
        original = {'cast': dict(states='pose', actors='poses', events='contacts', images={'left': 'L', 'right': 'R'})}
        replay.same_output(original,deepcopy(original))
        for key in original['cast']:
            changed = deepcopy(original)
            changed['cast'][key] = 'different'
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, key):
                replay.same_output(original,changed)
        with self.assertRaises(ValueError):
            replay.same_output(original,{})

    def test_independent_protocol_preserves_gate_metrics(self):
        controls = {tag: [{key: 1. for key in measure.trends.COLUMNS} for _ in range(4)] for tag in 'ABC'}
        binaries = {tag: {'studio.exe': ('2' if tag=='C' else '1')*64} for tag in controls}
        spec = dict(budgetMs=1000/90)
        self.assertFalse(measure.assess(controls,binaries,spec)['gate'])
        for trial in controls['C']:
            trial['gpu'] = 2.
            trial['intervalMain'] = 8.
        verdict = measure.assess(controls,binaries,spec)
        self.assertEqual(set(verdict['gate']), {'gpu','intervalMain','headroom:intervalMain'})
        self.assertEqual(verdict['candidate']['gpu']['up'], 4)
        for trials in controls.values():
            for row in trials:
                del row['gpu']
        with self.assertRaisesRegex(ValueError, 'Missing gate counters'):
            measure.assess(controls,binaries,spec)

    def test_timed_simulation_must_replay_same_business_state(self):
        first = dict(tick='17', draws='10', actors='3', hand_y='0.452', version='10002',
                     frame_ms='2.9', frame_start_ns='10000000', render_readback_bytes='262144')
        second = dict(first, tick='18')
        timed = dict(first, frame_ms='2.3', frame_start_ns='42000000', render_readback_bytes='0')
        baseline = measure.trajectory([first, second])
        self.assertEqual(baseline, measure.trajectory([timed, second]))
        for key in ('tick', 'draws', 'actors', 'hand_y', 'version'):
            self.assertNotEqual(baseline, measure.trajectory([{**timed, key:'0'}, second]))
        self.assertNotEqual(baseline, measure.trajectory([second, first]))

    def test_gpu_phase_clock_rejects_missing_or_displaced_writes(self):
        row = dict(gpu_ms='3.2', skin_ms='.1', shadow_ms='.35', surface_ms='2', filter_ms='.2',
                   style_ms='.3', read_ms='.15', display_ms='.1', exposure_gpu_ms='-1', filter_draws='2')
        replay.check_clocks([row, dict(row, filter_draws='0', filter_ms='0', gpu_ms='3.0')])
        for change in (dict(filter_ms='0',gpu_ms='3.0'), dict(gpu_ms='3.21'),
                       dict(skin_ms='0',gpu_ms='3.1'), dict(gpu_ms='-1')):
            with self.subTest(change=change), self.assertRaises(ValueError):
                replay.check_clocks([{**row,**change}])


if __name__ == '__main__':
    unittest.main()
