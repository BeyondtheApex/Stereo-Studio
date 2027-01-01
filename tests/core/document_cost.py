"""A/A/B evidence for file IO and isolated document decoding."""
import argparse
import hashlib
import itertools
import json
import math
from pathlib import Path
from statistics import median
import subprocess


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def inputs(args):
    return {k: dict(path=str(path.resolve()), sha256=digest(path), size=path.stat().st_size)
            for k, path in (("base", args.base), ("candidate", args.candidate), ("source", args.source))}


def collect(args):
    proof = inputs(args)
    args.out.mkdir(parents=True)
    result = dict(inputs=proof, iterations=args.iterations, runs=[])
    for index, order in enumerate(itertools.permutations(("base", "repeat", "candidate"))):
        for role in order:
            target = args.candidate if role == "candidate" else args.base
            output = subprocess.check_output([target, args.source, str(args.iterations)], timeout=120)
            row = json.loads(output)
            require(row["bytes"] == proof["source"]["size"] and row["iterations"] == args.iterations and
                    row["read_includes_parse"] is False and len(row["samples"]) == args.iterations,
                    "Changed input, timing boundaries or sample count")
            result["runs"].append(dict(round=index, role=role, **row))
    require(inputs(args) == proof, "Document or program changed")
    return result


def summarize(data):
    results = {}
    for metric in ("read_ms", "parse_ms", "dispose_ms"):
        groups = {k: [] for k in ("base", "repeat", "candidate")}
        for launch in data["runs"]:
            values = [x[metric] for x in launch["samples"]]
            require(all(math.isfinite(x) and x >= 0 for x in values), "Invalid time")
            samples = groups[launch["role"]]
            require(len(samples) == launch["round"], "Missing launch")
            samples.append(median(values))
        a, b, c = groups.values()
        require(len(a) == len(b) == len(c) == 6, "Unbalanced sample")
        results[metric] = dict(base=median(a), repeat=median(b), candidate=median(c),
                               paired=median(z-x for x,z in zip(a,c,strict=True)),
                               repeat_delta=median(z-y for y,z in zip(b,c,strict=True)),
                               control=median(abs(x-y) for x,y in zip(a,b,strict=True)),
                               lower=sum(z < min(x,y) for x,y,z in zip(a,b,c,strict=True)))
    return results


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("base", "candidate", "source", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--iterations", type=int, default=8)
    opts = parser.parse_args()
    report = collect(opts)
    report["summary"] = summarize(report)
    (opts.out / "measurements.json").write_text(json.dumps(report, allow_nan=False, indent=2)+"\n", encoding="utf8")
    print(json.dumps(report["summary"], indent=2))
