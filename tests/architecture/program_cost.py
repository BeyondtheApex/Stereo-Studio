"""Pair the same compiled IR against two native samplers. Each run is a fresh process."""
import argparse
import itertools
import json
from pathlib import Path
import math
import statistics as st
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2]/"tools"))
from workloads import validate, identity, sha, require


def compare(exes, src, repeats):
    pairs = []
    expected = None
    if "repeat" in exes:
        require(repeats % 6 == 0, "balanced A/A/B comparisons need a multiple of six rounds")
        orders = list(itertools.permutations(("A", "repeat", "B"))) * (repeats // 6)
    else:
        orders = [("A","B") if i%2 == 0 else ("B","A") for i in range(repeats)]
    for order in orders:
        values = {}
        for label in order:
            record = json.loads(subprocess.check_output([str(exes[label]), str(src)], timeout=90))
            stamp = {k:record[k] for k in ("keyCount","tracks","frames","iterations","fingerprint")}
            if expected is None:
                expected = stamp
            require(stamp == expected, f"changed program or samples {label} {src}")
            require(record["newCalls"] == 0, f"sampler allocations {label} {src}")
            require(len(record["coldMs"]) == 5 and len(record["batchesNs"]) == 31 and
                    record["iterations"] == 31*16*record["frames"], "changed sampling interval")
            require(all(0 < sample < 1e8 and math.isfinite(sample)
                        for sample in record["batchesNs"] + record["coldMs"]), "bad sample")
            values[label] = record
        pairs.append(values)
    stats = {}
    for key in ("decodeMs","p50Ns","p95Ns","p99Ns"):
        a = [p["A"][key] for p in pairs]
        b = [p["B"][key] for p in pairs]
        delta = [y-x for x,y in zip(a,b)]
        stats[key] = dict(A=st.median(a), B=st.median(b), delta=st.median(delta),
                          percent=st.median([(y/x-1)*100 for x,y in zip(a,b)]),
                          lower=sum(d<0 for d in delta))
        if "repeat" in exes:
            r = [p["repeat"][key] for p in pairs]
            stats[key].update(repeat=st.median(r), control=st.median(abs(x-y) for x,y in zip(a,r)),
                              repeat_delta=st.median(y-x for x,y in zip(r,b)),
                              lower_both=sum(z < min(x,y) for x,y,z in zip(a,r,b)),
                              higher_both=sum(z > max(x,y) for x,y,z in zip(a,r,b)))
    return dict(input=sha(src), state=expected, stats=stats, pairs=pairs, orders=orders)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("--inputs", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--repeat", type=int, default=9)
    parser.add_argument("--control", action="store_true", help="repeat the baseline in all A/A/B permutations")
    parser.add_argument("--cases", nargs="+", default=["rigid", "cast", "directed"])
    args = parser.parse_args()
    require(2 <= args.repeat <= 100, "use 2..100 paired runs")
    require(not args.out.exists(), "pick a fresh report file")
    plan = validate(args.inputs)
    exes = {"A":args.baseline.resolve(),"B":args.candidate.resolve()}
    if args.control:
        exes["repeat"] = exes["A"]
    hashes = lambda: {k:sha(v) for k,v in exes.items()}
    report = dict(programs=hashes(), manifest=identity(plan), repeat=args.repeat, cases={})
    for name in args.cases:
        src=args.inputs / plan["cases"][name]["path"]
        case=compare(exes,src,args.repeat)
        report["cases"][name]=case
        print(name, "baseline, candidate, median paired difference")
        for field,s in case["stats"].items():
            print(field, *(round(s[k],3) for k in ("A","B","delta","percent")), s["lower"],flush=True)
    require(report["programs"]==hashes() and validate(args.inputs)==plan, "changed during trial")
    args.out.parent.mkdir(exist_ok=True,parents=True)
    with args.out.open("x",encoding="utf-8") as f:
        json.dump(report,f,indent=2,allow_nan=False)


if __name__ == "__main__":
    main()
