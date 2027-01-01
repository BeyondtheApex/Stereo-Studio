"""Load-set contracts. No game runtime or generated shader module is needed here."""
import copy
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import workloads as w


class Workloads(unittest.TestCase):
    def test_versions_and_dependencies(self):
        plan = w.spec()
        for name, item in plan["cases"].items():
            with self.subTest(name=name):
                source = w.read(w.ROOT / item["source"])
                self.assertEqual(w.identity(source), item["ir"])
                self.assertEqual(source["views"], ["left", "right"])
                self.assertGreater(item["frames"], plan["settings"]["warmup"])
                self.assertEqual(source.get("samples", 1), item["samples"])
                for model in item["assets"]:
                    self.assertEqual(w.sha(w.ROOT / model), plan["assets"][model])

    def test_frozen_shader_revisions(self):
        plan = w.spec()
        live = plan["cases"]
        self.assertEqual(w.shader_revision(plan, live), {})
        for revision in plan["archivedShaders"]:
            archive = copy.deepcopy(live)
            for name, pin in revision.items():
                ir = w.read(w.ROOT / live[name]["source"])
                ir["shading"]["module"] = pin["module"]
                self.assertEqual(w.identity(ir), pin["ir"])
                self.assertNotEqual(pin["shader"], live[name]["shader"])
                archive[name].update(ir=pin["ir"], shader=pin["shader"])
            archive["cast-4"] = archive["cast"]
            self.assertEqual(w.shader_revision(plan, archive), revision)
            for invalid in (live["cast"], {"shader": "0" * 64}):
                archive["cast-4"] = invalid
                with self.assertRaisesRegex(ValueError, "shader revision"):
                    w.shader_revision(plan, archive)

    def test_mixed_shader_revisions(self):
        plan = w.spec()
        for previous, current in zip(plan["archivedShaders"], plan["archivedShaders"][1:]):
            mixed = copy.deepcopy(plan["cases"])
            for name, pin in (("directed", previous["directed"]), ("cast", current["cast"])):
                mixed[name].update(ir=pin["ir"], shader=pin["shader"])
            with self.assertRaisesRegex(ValueError, "shader revision"):
                w.shader_revision(plan, mixed)

    def test_scaling(self):
        src = w.read(w.ROOT / w.spec()["cases"]["cast"]["source"])
        for n in (2, 4, 16, 64):
            with self.subTest(actors=n):
                expanded = w.scale_cast(copy.deepcopy(src), n)
                roles = expanded["cast"]["roles"]
                self.assertEqual(len(roles), n - 1)
                self.assertEqual(len({r["name"] for r in roles}), n - 1)
                for role in roles[1:]:
                    self.assertEqual(role["skeleton"], roles[0]["skeleton"])
                    self.assertIsNot(role["skeleton"], roles[0]["skeleton"])
                    moved = []
                    for orig, test in zip(roles[0]["tracks"], role["tracks"], strict=True):
                        if orig != test:
                            moved.append(orig["target"])
                            for a, b in zip(orig["keys"], test["keys"], strict=True):
                                self.assertEqual(a["t"], b["t"])
                                self.assertEqual(a["ease"], b["ease"])
                                self.assertEqual(b["value"][1], a["value"][1])
                    self.assertEqual(set(moved), {"actor.feet", "actor.rightHand", "actor.rightElbow"})
                del roles[1:]
                self.assertEqual(src, expanded)
        for n in (-1, 1, 65):
            with self.assertRaises(ValueError):
                w.scale_cast(copy.deepcopy(src), n)

    def test_drift_and_inventory(self):
        with tempfile.TemporaryDirectory() as work:
            target = Path(work) / "base"
            manifest = w.prepare(target, ["rigid", "mixed"])
            self.assertEqual(w.validate(target), manifest)
            with self.assertRaises(ValueError):
                w.prepare(target, ["rigid"])
            for field, value in (("samples", 4), ("flags", []), ("frames", 2), ("roles", 2)):
                bad = copy.deepcopy(manifest)
                bad["cases"]["mixed"][field] = value
                (target / "workload.json").write_text(json.dumps(bad), encoding="utf-8")
                with self.assertRaisesRegex(ValueError, "altered case"):
                    w.validate(target)
            (target / "workload.json").write_text(json.dumps(manifest), encoding="utf-8")
            extra = target / "other"
            extra.touch()
            with self.assertRaisesRegex(ValueError, "inventory"):
                w.validate(target)
            extra.unlink()
            model = "assets/characters/studio.glb"
            (target / model).write_bytes(b"damage")
            manifest["inputs"][model] = w.sha(target / model)
            (target / "workload.json").write_text(json.dumps(manifest), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "input drift"):
                w.validate(target)

    def test_sampling_is_a_distinct_workload(self):
        with tempfile.TemporaryDirectory() as root:
            a, b = Path(root)/"raw", Path(root)/"sampled"
            cases = ["rigid", "mixed"]
            base = w.prepare(a, cases)
            profile = w.prepare(b, cases, sampling=True)
            self.assertEqual(base["inputs"], profile["inputs"])
            self.assertNotEqual(w.identity(base), w.identity(profile))
            self.assertEqual(w.validate(b), profile)
            for name in cases:
                src = base["cases"][name]
                self.assertEqual(profile["cases"][name], dict(src, flags=[*src["flags"], "--interpolate-physics"]))
            for mutant in (dict(profile, sampling=1), dict(profile, cases=base["cases"]),
                           dict(base, cases=profile["cases"])):
                (b/"workload.json").write_text(json.dumps(mutant), encoding="utf8")
                with self.assertRaises(ValueError):
                    w.validate(b)
            with self.assertRaises(ValueError):
                w.prepare(Path(root)/"idle", ["cast"], sampling=True)

    def test_partial_failures(self):
        with tempfile.TemporaryDirectory() as work:
            target = Path(work) / "base"
            for names, casts in (([], []), (["mixed"], [4]), (["cast"], [2]), (["rigid", "rigid"], [])):
                with self.assertRaises(ValueError):
                    w.prepare(target, names, casts)
                self.assertFalse(target.exists())


if __name__ == "__main__":
    unittest.main()
