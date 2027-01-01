"""CPU-only release checks using tiny synthetic measurements."""
import csv
import json
import tempfile
import unittest
import zipfile
from pathlib import Path

import nacre as n


class ReleaseChecks(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)

    def test_relative_launchers(self):
        wrappers = n.launchers()
        for name in ('Play', 'Stereo', 'Photos'):
            script = wrappers[name+'.cmd'].decode('ascii')
            self.assertIn('"%~dp0player\\studio.exe"', script)
            self.assertNotIn('--program', script)
            self.assertIn('\r\n', script)
            if name == 'Photos':
                self.assertIn('--capture "%~dp0Photographs"', script)
                self.assertIn('--exact', script)
            else:
                self.assertIn('--no-capture', script)
                self.assertIn('--headless --frames 4', script)

    def test_zip_must_match_directory(self):
        dest = self.root / 'Nacre'
        dest.mkdir()
        (dest / 'Play.cmd').write_bytes(b'control')
        for trial, content, extra, error in (
            ('clean', b'control', False, None),
            ('wrong', b'changed', False, 'differs'),
            ('extra', b'control', True, 'Unexpected'),
        ):
            target = self.root / (trial+'.zip')
            with zipfile.ZipFile(target, 'x') as z:
                z.writestr('Nacre/Play.cmd', content)
                if extra:
                    z.writestr('../extra.txt', b'x')
            if error:
                with self.assertRaisesRegex(ValueError, error):
                    n.verify_zip(target, dest)
            else:
                n.verify_zip(target, dest)

    def write_photos(self):
        rows = []
        for i, seconds in enumerate(n.TIMES):
            frame = 10*i + 4
            folder = self.root / f'f{i:08d}_{frame}'
            folder.mkdir()
            for name in n.FILES:
                (folder / name).write_bytes(f'{i}.{name}'.encode())
            taps = [dict(frame=frame+k, version=(1<<40)+frame+k, seconds=seconds+k/360., weight=1./9)
                    for k in range(-4, 5)]
            rows.append(dict(index=i, frame=frame, version=(1<<40)+frame, path=folder.name, files=sorted(n.FILES),
                             layers=2, width=1920, height=1080, eyes=['left','right'], status='written',
                             depthMeters=True, syntheticDng=True, invalidDepth=0, nonFiniteSamples=0,
                             seed=31, timing={'sampleSeconds':seconds}, timeSeconds=seconds,
                             shutter={'exposureIndex':i, 'taps':taps}, writeMs=.12))
        def commit():
            (self.root/'manifest.jsonl').write_text('\n'.join(map(json.dumps, rows)), encoding='utf8')
            return n.photos(self.root)
        return rows, commit

    def test_seed_and_content_are_stable_but_costs_vary(self):
        rows, save = self.write_photos()
        before = save()
        rows[0]['writeMs'] = 1.35
        self.assertEqual(save(), before)
        rows[0]['seed'] += 1
        self.assertNotEqual(save()[0], before[0])
        (self.root / rows[0]['path'] / 'left.dng').write_bytes(b'changed')
        self.assertNotEqual(save()[1], before[1])
        rows[1]['shutter']['taps'][3]['weight'] += .01
        with self.assertRaisesRegex(ValueError, 'grid'):
            save()

    def test_invalid_photo(self):
        rows, save = self.write_photos()
        original = rows[0]
        for bad in ({'index':1}, {'eyes':['right', 'left']}, {'depthMeters':False}, {'path':'../photos'},
                    {'files':['left.dng']}, {'version':original['version']+1}, {'status':'dropped'}):
            rows[0] = {**original, **bad}
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                save()

    def test_loop_requires_same_pose_and_both_eyes(self):
        graph = {'duration':.05, 'sequence':{'markers':[{'name':'turn'}]}}
        frames = []
        poses = []
        display = self.root / 'display'
        display.mkdir()
        for i in range(8):
            epoch = i//3 + 1
            row = dict(frame=i, tick=i%3*2, time_s=(i%3)/60., version=(epoch<<40)+i,
                       loop_reset_ms=int(i in (3, 6)))
            frames.append(row)
            poses.append(dict(epoch=epoch, frame=i, tick=row['tick'], palm=i%3))
            for eye in ('', '-right'):
                (display / f'f{i:06d}{eye}.png').write_text(str(i%3)+eye)
        def write(name, rows):
            with (self.root / name).open('w', encoding='utf8', newline='') as f:
                w = csv.DictWriter(f, list(rows[0]))
                w.writeheader()
                w.writerows(rows)
        write('metrics.csv', frames)
        write('actors.csv', poses)
        events = [dict(type=t, name='turn', epoch=e) for e in (1, 2) for t in ('marker','grab','release')]
        (self.root/'events.jsonl').write_text('\n'.join(map(json.dumps, events)), encoding='utf8')
        self.assertEqual(n.cycles(self.root, graph)['cuts'], [3,6])
        poses[5]['palm'] += .1
        write('actors.csv', poses)
        with self.assertRaisesRegex(ValueError, 'drift'):
            n.cycles(self.root, graph)
        poses[5]['palm'] = 2
        write('actors.csv', poses)
        (display/'f000007-right.png').write_bytes(b'bad')
        with self.assertRaisesRegex(ValueError, 'cyclic image'):
            n.cycles(self.root, graph)


if __name__ == '__main__':
    unittest.main()
