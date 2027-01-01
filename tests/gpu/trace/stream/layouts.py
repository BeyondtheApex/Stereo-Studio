"""Locate added cold descriptor checks. This audit cannot authorize a timing run."""
import argparse
from pathlib import Path
import json

from run import compare_builds, digest, dump, require, validate
from paired import compact_events

CHECK = "vkGetDescriptorSetLayoutSupport"
CREATE = "vkCreateDescriptorSetLayout"
SUBMIT = "vkQueueSubmit2"


def commands(root, key):
    with (root / "api" / key / "api.txt").open(encoding="utf8") as stream:
        return [call for _, _, call, _ in compact_events(stream)]


def expansion(prior, current, added):
    first = prior.index(SUBMIT)
    require(CREATE not in prior[first:] and CHECK not in prior[first:], "Late baseline layout")
    expected = []
    inserted = []
    for call in prior[:first]:
        if call == CREATE and (not expected or expected[-1] != CHECK):
            inserted.append(len(expected))
            expected.append(CHECK)
        expected.append(call)
    require(len(inserted) == added, "Different number of missing checks")
    require(expected == current[:len(expected)], "Unexpected initialization sequence")
    require(prior[first:] == current[len(expected):], "Changed commands after first submission")
    return dict(previous=prior.count(CHECK), current=current.count(CHECK), layouts=current.count(CREATE),
                insertedAt=inserted, firstSubmission=len(expected), matchedFromSubmission=len(prior)-first)


def check(before, base_exe, after, exe, added):
    require(added > 0, "Expected added cold layout checks")
    current = json.loads((after / "verification.json").read_bytes())
    validate(current, exe, after / "inputs")
    try:
        compare_builds(current, before, base_exe)
    except ValueError as error:
        if error.args != (("Different workload, outputs or API calls", "api"),):
            raise
        refusal = str(error)
    else:
        raise ValueError("No API difference to explain")
    prior = json.loads((before / "verification.json").read_bytes())
    for field in ("plans", "verify", "artifacts", "controls", "skipped", "resize"):
        require(prior[field] == current[field], "Changed proof", field)
    for route, receipt in prior["waits"].items():
        require(all(current["waits"][route][k] == v for k, v in receipt.items() if k != "log"),
                "Changed waits", route)
    require(prior["api"].keys() == current["api"].keys(), "Different routes")
    routes = {}
    for key, old in prior["api"].items():
        new = current["api"][key]
        require(dict(old, calls={**old["calls"], CHECK: old["calls"][CHECK] + added}) == new,
                "Unexpected API change", key)
        routes[key] = expansion(commands(before, key), commands(after, key), added)

    a, b = commands(before, "update"), commands(after, "update")
    pos = routes["update"]["insertedAt"][-1]
    without = b[:pos] + b[pos+1:]
    failures = {}
    for label, trial in (("missing probe", without), ("late probe", without + [CHECK]),
                         ("extra probe", [CHECK] + b), ("additional submission", b + [SUBMIT])):
        try:
            expansion(a, trial, added)
        except ValueError as error:
            failures[label] = str(error)
        else:
            raise ValueError("Accepted altered command sequence", label)
    return dict(strictComparison=refusal, timingEligible=False, before=digest(before / "verification.json"),
                after=digest(after / "verification.json"), routes=routes, rejected=failures)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for field in ("before", "base-exe", "after", "exe", "out"):
        parser.add_argument("--" + field, type=Path, required=True)
    parser.add_argument("--added", type=int, required=True)
    args = parser.parse_args()
    report = check(args.before, args.base_exe, args.after, args.exe, args.added)
    dump(args.out, report)
    print("Different startup commands", len(report["routes"]), "routes. Strict timing comparison refused.")
