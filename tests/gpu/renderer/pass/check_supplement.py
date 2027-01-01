"""Check negative cases in memory using real validation blocks from both studies."""
import argparse
import copy
import json
from pathlib import Path
import unittest

import batch_cost
import interleaved_cost


def read(path):
    return json.loads(path.read_bytes())


def check_batch(root, test):
    setup = read(root / "setup.json")
    for n in batch_cost.SIZES:
        doc = read(root / f"check-{n}-batch.json")
        batch_cost.verify_case(doc, n, "batch", "validate", setup)
        with test.assertRaisesRegex(RuntimeError, "extensions.instances"):
            batch_cost.verify_case(doc, n, "split", "validate", setup)
        for key in ("queueSubmissions", "gpuWaits", "dispatches", "importedHandles",
                    "ownershipBarriers", "internalBarriers"):
            bad = copy.deepcopy(doc)
            bad["runs"][0]["extensions." + key] += 1
            reason = "internal barriers" if key == "internalBarriers" else key
            with test.assertRaisesRegex(RuntimeError, reason):
                batch_cost.verify_case(bad, n, "batch", "validate", setup)
        plan = read(root / "split" / f"prism-{n}-0.ir.json")
        batch_cost.plans(plan)
        views = [view for step in plan["steps"] for view in step["bindings"]]
        views[1]["id"] = views[0]["id"]
        with test.assertRaisesRegex(RuntimeError, "independent image"):
            batch_cost.plans(plan)


def check_interleaved(root, test):
    setup = read(root / "setup.json")
    for name, phase, n, kind, first in interleaved_cost.jobs(setup):
        if phase != "validate":
            continue
        doc = read(root / (name + ".json"))

        def verify(trial):
            interleaved_cost.analyze(trial, phase, n, kind, first, setup)

        verify(doc)
        runs = doc["runs"]
        with test.assertRaisesRegex(RuntimeError, "wrong interleaved workload"):
            verify(dict(doc, runs=runs[:-1]))
        with test.assertRaisesRegex(RuntimeError, "extensions.libraries"):
            verify(dict(doc, runs=runs[:4] + runs[:4]))
        with test.assertRaisesRegex(RuntimeError, "extensions.libraries"):
            verify(dict(doc, runs=[runs[1], runs[0], *runs[2:]]))
        bad = copy.deepcopy(doc)
        bad["runs"][-1]["samples"].pop()
        with test.assertRaisesRegex(RuntimeError, "missing samples"):
            verify(bad)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("batch", type=Path)
    parser.add_argument("interleaved", type=Path)
    args = parser.parse_args()
    test = unittest.TestCase()
    check_batch(args.batch, test)
    check_interleaved(args.interleaved, test)
    print("Verified paired views, counters, block order and missing data rejections.")
