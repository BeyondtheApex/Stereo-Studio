"""Synthetic counterexamples for animation trace and timed traffic replay."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from animation_views import match, traffic


def fixture():
    records = []
    for i in range(4):
        frame = i - 2
        display = 0 if i < 2 else (1 << 40) | frame
        slot = 2 * (i % 2) + 1
        weight = 144 if frame == 0 else 128
        records.extend((
            f"skin_publication world=1 generation=1 sequence={i+1} display={display} actors=2 "
            f"joints=11392 morphs=128 totalWeight={weight} payload=11520 copies=4 flushes=2 "
            f"jointSlot={slot} shapeSlot={slot+1}",
            f"skin_dispatch display={display} groups=2958",
            f"gpu_schedule frame={max(0,frame)} prime={int(i<2)} tasks=9 resources=28 record_us=0.4",
        ))
        if i >= 2:
            records.append(f"gpu_outputs frame={frame} submissions=1 upload_bytes={12400+weight} read_bytes=0")
    records.append("Vulkan errors=0 warnings=0")
    probe = "\n".join(records)
    base = "\n".join(line for line in records if not line.startswith("skin_"))
    return base, probe, dict(frames=2, actors=2, joints=11392, morphs=128, other=1008, groups=2958)


class PaletteTraffic(unittest.TestCase):
    def test_mapped_writes(self):
        base, probe, spec = fixture()
        self.assertEqual(traffic(base.replace("0.4", "0.9"), probe, spec), [12544, 12528])

    def test_reject_stale_or_extra_work(self):
        base, probe, spec = fixture()
        for before, after in (
            ("sequence=4", "sequence=3"),
            ("generation=1", "generation=2"),
            ("shapeSlot=4", "shapeSlot=1"),
            ("tasks=9", "tasks=10"),
            ("copies=4", "copies=5"),
            ("flushes=2", "flushes=3"),
            ("groups=2958", "groups=0"),
            ("totalWeight=144", "totalWeight=128"),
            ("submissions=1", "submissions=2"),
            ("read_bytes=0", "read_bytes=4"),
            ("read_bytes=0", "read_bytes=4 read_bytes=0"),
            ("skin_dispatch ", "missing_dispatch "),
            ("gpu_outputs ", "missing_output "),
        ):
            with self.subTest(before=before, after=after), self.assertRaises(ValueError):
                traffic(base, probe.replace(before, after), spec)

    def test_equal_totals_do_not_hide_wrong_frames(self):
        rows = [dict(frame=i, render_upload_bytes=n, render_readback_bytes=0)
                for i, n in enumerate((12544, 12528))]
        match(rows, [12544, 12528])
        for bad in ([12528, 12544], [12544], [12544, 12528, 12528]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                match(rows, bad)
        rows[-1]["render_readback_bytes"] = 4
        with self.assertRaises(ValueError):
            match(rows, [12544, 12528])


if __name__ == "__main__":
    unittest.main()
