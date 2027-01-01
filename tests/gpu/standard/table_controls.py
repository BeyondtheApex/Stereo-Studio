"""Run tamper controls against copies of a normal and reverse table measurement."""
import argparse
import copy
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory

from compare_tables import check_control, digest, dump, load_records, read, require


def audit(normal, reverse, plans):
    _, old = load_records(normal, plans)
    proof, new = load_records(reverse, plans)
    require(old == check_control(normal, plans, proof) and len(old) == len(new) == 180, "Incomplete comparison")
    errors = {}

    def reject(name, reason, operation):
        try:
            operation()
        except ValueError as failure:
            if reason not in str(failure):
                raise
            errors[name] = str(failure)
        else:
            raise AssertionError("Accepted damaged "+name)

    with TemporaryDirectory() as temporary:
        root = Path(temporary)/"reverse"
        shutil.copytree(reverse, root)
        checks = root/"verified.json"
        meta = root/"measurements.json"
        runs = read(meta)
        timing = root/"timing/000/timing.log"
        verify = next((root/"verify").rglob("run.log"))
        for path, expected in ((timing, "Timing record"), (checks, "Changed verification record"),
                               (verify, "Changed verification")):
            old = path.read_bytes()
            path.write_bytes(old + b"\n")
            reject(path.name, expected, lambda: load_records(root, plans))
            path.write_bytes(old)
        changed = copy.deepcopy(runs)
        changed["runs"][0]["role"] = "invalid"
        dump(meta, changed)
        reject("role", "Timing record", lambda: load_records(root, plans))
        dump(meta, dict(runs, runs=runs["runs"][:-1]))
        reject("missing", "shorter", lambda: load_records(root, plans))
        reject("control", "Wrong control measurements",
               lambda: check_control(normal, plans, dict(proof, reverseOf="0"*64)))
    return dict(rejected=errors, normal=digest(normal/"measurements.json"), reverse=digest(reverse/"measurements.json"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("normal", "reverse", "plans", "out"):
        parser.add_argument("--"+flag, required=True, type=Path)
    args = parser.parse_args()
    if not __debug__:
        parser.error("Replaying the standard checks requires assertions")
    require(not args.out.exists(), "Choose a new report")
    result = audit(args.normal, args.reverse, args.plans)
    dump(args.out, result)
    print("Rejected", len(result["rejected"]), "invalid measurement records")
