"""Check that solver comparison tools reject incomplete or changed evidence."""
import copy
from pathlib import Path
import tempfile
import unittest

from provider_cost import check_solver
from provider_stress import compare_pool, growth_profile, retained_reads
from provider_joint import compare
from pool_matrix import SHORT
from pool_cost import verify_pair
from provider_packages import compare_packages
from pool_compare import compare as compare_mapping


class Evidence(unittest.TestCase):
    def test_cost_workload(self):
        clock = dict(rate=120, fps=90)
        for case, steps, grabs, touches, mode, frames, prewarm in (
                ("rigid", 960, 1, 1, "direct", 721, 2), ("mixed", 960, 1, 0, "direct", 721, 14),
                ("cast", 0, 0, 0, "inactive", 796, 0)):
            prefix = f"warmup_physics_steps={prewarm} load_ms=35.3\n" if prewarm else ""
            log = prefix + (f"start extent=1920x1080x2 physics={mode} frames={frames}\n"
                            f"physics steps={steps} grabs={grabs} releases={grabs} touches={touches} "
                            "missing=0 peak_height=1 errors=0 warnings=0 sdk_submits=0 timed=0 sdk_ms=0\n")
            check_solver(log, case, frames, clock)
            for field in ("physics", "frames", "steps", "grabs", "releases", "touches", "missing",
                          "errors", "warnings", "sdk_submits", "timed"):
                with self.subTest(case=case, field=field):
                    with self.assertRaises(ValueError):
                        check_solver(log.replace(field+"=", field+"=3"), case, frames, clock)
            with self.assertRaises(ValueError):
                check_solver(log*2, case, frames, clock)
            with self.assertRaises(ValueError):
                check_solver("warmup_physics_steps=2 load_ms=3\n"+log, case, frames, clock)

    def test_paired_windows(self):
        def batch(reverse):
            row = dict(scope="trajectory", warm=45, frames=676, blockers=[],
                       samples=dict(ms=[[1, 2], [3, 4], [2, 3]]),
                       changes=dict(ms=dict(flag="review"), cycles=dict(flag="pass")))
            return dict(subject=dict(sdk="pinned", inputs="source"), raw=str(reverse),
                        reverse=reverse, cases=dict(rigid=row))

        result = batch(True)
        other = batch(False)
        other["cases"]["rigid"]["samples"]["ms"][-1] = [4, 5]
        verify_pair(result, other)
        self.assertEqual(result["cases"]["rigid"]["both"]["ms"]["paired"], 1)
        self.assertEqual(result["cases"]["rigid"]["reviewedTwice"], ["ms"])
        for field, value in (("raw", "True"), ("reverse", True), ("reverse", 0), ("cases", {}),
                             ("subject", dict(sdk="changed", inputs="source"))):
            with self.subTest(field=field), self.assertRaises(ValueError):
                verify_pair(batch(True), {**other, field: value})
        for field, value in (("scope", "other"), ("warm", 44), ("frames", 672), ("blockers", ["dropped"])):
            with self.subTest(field=field), self.assertRaises(ValueError):
                changed = batch(False)
                changed["cases"]["rigid"][field] = value
                verify_pair(batch(True), changed)

    def test_relocated_stereo(self):
        def replay(active):
            counts = "physics steps={} grabs=0 errors=0 warnings=0 sdk_submits={}"
            eyes = {f"f{i:06}{eye}.png": str(n + 1)*64
                    for i in (0, 11) for n, eye in enumerate(("", "-right"))}
            return dict(mode="direct" if active else "inactive", source=("a" if active else "b")*64,
                        content="c"*64, eyes=eyes, counters=counts.format(44*active, 138*active))

        rows = [dict(build=mode, player=str(i)*64, static=replay(False),
                     active=replay(True) if i else dict(source="a"*64, refused=True))
                for i, mode in enumerate(("NONE", "MODULE", "BUILTIN"))]
        compare_packages(rows)
        with self.assertRaises(ValueError):
            compare_packages(rows[:2]+[rows[1]])
        for mode, key, field, changed in (
                (0, "active", "refused", False), (0, "static", "source", "d"*64),
                (2, "active", "content", "e"*64), (1, "active", "counters", "partial")):
            with self.subTest(field=field), self.assertRaises(ValueError):
                mutation = copy.deepcopy(rows)
                mutation[mode][key][field] = changed
                compare_packages(mutation)
        for frame in rows[1]["active"]["eyes"]:
            with self.subTest(frame=frame), self.assertRaises(ValueError):
                mutation = copy.deepcopy(rows)
                mutation[1]["active"]["eyes"][frame] = "f"*64
                compare_packages(mutation)

    def test_joint(self):
        control = dict(scene=dict(data="scene", options="options", workload="world",
                                  module="host-a", shaderCode="a"),
                       frames=390, counters="receipts", frame50={"px_tick": "66"}, eyes={"left": "L", "right": "R"},
                       interval50={"allocations": 0, "binds": 13}, totals=dict(binds=69, allocations=9, frees=1, pipelines=0))
        candidate = copy.deepcopy(control)
        candidate["scene"].update(module="host-b", shaderCode="b")
        compare(control, candidate)
        for section, key, value in (
            ("scene", "data", "other"), ("scene", "options", "reduced"), ("scene", "workload", "other"),
            ("eyes", "right", "L"), ("frame50", "px_tick", "67"), ("interval50", "allocations", 1),
            ("totals", "allocations", 10), ("totals", "pipelines", 1), ("totals", "binds", 70),
            (None, "frames", 389), (None, "counters", "lost"),
        ):
            with self.subTest(section=section, key=key):
                bad = copy.deepcopy(candidate)
                (bad[section] if section else bad)[key] = value
                with self.assertRaises(AssertionError):
                    compare(control, bad)

    def test_growth_profile(self):
        rows = [f"growth_profile mode=rigid tick={i} submits={i+2} timed={i+2} gpu_ns={i*i*1000} "
                f"wait_ns={i*2000} private_bytes={1000+i} logical={i+1} reserved=128" for i in range(75)]
        cases = dict(rigid=dict(submissions=76, initial=1, logical=75, reserved=128))
        log = "\n".join(rows)
        observed = growth_profile(log, cases)["rigid"]
        self.assertEqual(observed["gpuUs"], dict(p50=83, p95=141, p99=147))
        self.assertEqual(observed["privatePeak"], 1074)
        self.assertEqual(observed["timed"], 64)
        self.assertEqual(observed["gpuPeakTick"], 74)
        self.assertEqual(observed["waitPeakTick"], 11)
        for field, value in (("tick=55 ", "tick=56 "), ("timed=55 ", "timed=54 "),
                             ("timed=2 ", "timed=1 "),
                             ("gpu_ns=49000 ", "gpu_ns=1 "), ("wait_ns=6000 ", "wait_ns=1 "),
                             ("private_bytes=1004 ", "private_bytes=0 "), ("logical=4 ", "logical=129 "),
                             ("reserved=128", "reserved=0"), ("mode=rigid ", "mode=missing ")):
            with self.subTest(field=field):
                self.assertIn(field, log)
                with self.assertRaises(ValueError):
                    growth_profile(log.replace(field, value, 1), cases)

    def test_mapped_controls(self):
        rows = ["device=same", *(f"pooled_snapshot tick={i} sequence={i+1} digest={i*i}" for i in range(11,43))]
        for scene in ("rigid", "pad", "fluid", "both"):
            rows.extend(f"growth_profile mode={scene} tick={i} submits={i+2} timed={i+2} gpu_ns={i*1000} "
                        f"wait_ns={i*2000} private_bytes=1024 logical=16 reserved=128 "
                        "cached=4 cached_reserved=96 cached_blocks=1" for i in range(75))
            rows.extend(f"growth_step mode={scene} tick={t} binds={int(t==1)} alloc=0 free=0"
                        for t in (1, 50, 66))
            rows.append(f"growth mode={scene} ticks=74 binds=1 alloc=0 free=0 initial=16 logical=16 "
                        "reserved=128 peak_device=10 submissions=76")
            rows.append(f"mapped_retired mode={scene} reserved=128 cached_reserved=96 cached_blocks=1")
        ordinary = "\n".join(rows)
        compact = ordinary.replace("reserved=128", "reserved=64").replace("cached_reserved=96", "cached_reserved=32")
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            (folder/"ordinary.log").write_text(ordinary, encoding="utf8")
            path = folder/"compact.log"
            path.write_text(compact, encoding="utf8")
            self.assertEqual(compare_mapping(folder, "growth")["cases"]["both"]["final_delta"], -64)
            for before, after in (("device=same", "device=other"), ("digest=121", "digest=0"),
                                  ("binds=1", "binds=2"), ("tick=74 ", "tick=75 "),
                                  ("cached=4", "cached=5"), ("cached_reserved=32", "cached_reserved=31"),
                                  ("tick=50 binds=0 alloc=0", "tick=50 binds=0 alloc=1"),
                                  ("mapped_retired mode=fluid", "mapped_retired mode=pad"),
                                  ("reserved=64 cached_reserved=32", "reserved=129 cached_reserved=97"),
                                  ("peak_device=10", "peak_device=12")):
                with self.subTest(before=before):
                    self.assertIn(before, compact)
                    path.write_text(compact.replace(before, after, 1), encoding="utf8")
                    with self.assertRaises(ValueError):
                        compare_mapping(folder, "growth")

    def test_mapped_matrix(self):
        rows = ["device=same validation=1"]
        for bodies, slots, channels in SHORT:
            for ordinary in (1, 0):
                rows.append(f"mapped_case bodies={bodies} slots={slots} channels={channels} ordinary={ordinary}")
                rows.extend(f"mapped_tick tick={i} used=64 cached=16 other=48 reserved={32+ordinary} "
                            f"binds=10 submits={i+1} digest={i*i}" for i in range(75))
                rows.append(f"mapped_end cached={32*ordinary} blocks={ordinary}")
        complete = "\n".join(rows)
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            path = folder/"matrix.log"
            path.write_text(complete, encoding="utf8")
            self.assertEqual(len(compare_mapping(folder, "matrix")["cases"]), 19)
            for before, after in (("slots=64", "slots=4"), ("tick=12 ", "tick=13 "),
                                  ("reserved=32 ", "reserved=34 "), ("digest=25", "digest=36"),
                                  ("binds=10", "binds=11"), ("submits=18", "submits=17"),
                                  ("mapped_end cached=0 blocks=0", "mapped_end cached=32 blocks=0")):
                with self.subTest(before=before):
                    self.assertIn(before, complete)
                    path.write_text(complete.replace(before, after, 1), encoding="utf8")
                    with self.assertRaises(ValueError):
                        compare_mapping(folder, "matrix")

    def test_retained_publications(self):
        rows = [f"held_read mode={name} tick={tick} pose={pose} pad={pad} fluid={fluid}"
                for name, pose, pad, fluid in (("rigid",114828,0,0), ("pad",7280,143,0),
                                                ("fluid",7280,0,414), ("both",7280,143,414))
                for tick in range(120,961,120)]
        log = "\n".join(rows)
        self.assertEqual(sum(map(len, retained_reads(log).values())), 32)
        for field in ("tick", "mode", "pose", "pad", "fluid"):
            with self.subTest(field=field), self.assertRaises(ValueError):
                retained_reads(log.replace(field+"=",field+"=99",1))
        with self.assertRaises(ValueError):
            retained_reads(log+"\n"+rows[0])

    def test_pool(self):
        rows = [["direct", 4097, i-3, i, i+1, i*5] for i in range(11, 43)]
        lines = [f"pooled_snapshot tick={i} sequence={i+1} digest={i*5}" for i in range(11, 43)]
        for mode in ("rigid", "pad", "fluid", "both"):
            for tick in (50, 66):
                lines.append(f"growth_step mode={mode} tick={tick} binds=1 alloc=0 free=0")
            lines.append(f"growth mode={mode} ticks=74 binds=2 alloc=0 free=0 initial=1 logical=2 reserved=4 submissions=80")
        source = "\n".join([*lines, "100% tests passed"])
        with tempfile.TemporaryDirectory() as d:
            file = Path(d) / "pool.log"
            file.write_text(source)
            self.assertEqual(compare_pool(file, rows)["matched"], 32)
            file.write_text("12: device=reference validation=0\n" + source)
            with self.assertRaises(ValueError):
                compare_pool(file, rows, "device=reference validation=1")
            # Include a regression with internally consistent rows and totals.
            file.write_text(source.replace("tick=50 binds=1 alloc=0", "tick=50 binds=1 alloc=1")
                                  .replace("ticks=74 binds=2 alloc=0", "ticks=74 binds=2 alloc=1"))
            with self.assertRaises(ValueError):
                compare_pool(file, rows)
            for before, after in (
                ("digest=55", "digest=56"), ("tick=66 binds=1", "tick=50 binds=1"),
                ("binds=2", "binds=1"), ("alloc=0", "alloc=1"), ("reserved=4", "reserved=1"),
                ("submissions=80", "submissions=0"), ("100% tests passed", "incomplete"),
            ):
                with self.subTest(field=before):
                    file.write_text(source.replace(before, after, 1))
                    with self.assertRaises(ValueError):
                        compare_pool(file, rows)


if __name__ == "__main__":
    unittest.main()
