"""Measure a verified standard scene with the same material set under seven descriptor layouts."""
import argparse
import hashlib
import json
import math
from pathlib import Path
import re
from statistics import median
import subprocess

from bindless import STRATEGIES, digest, inventory

ROLES = ("direct", "small", "wide", "runtime", "partial", "direct2", "variable", "wide2", "late")
FRAMES = 180


def require(test, reason):
    if not test:
        raise ValueError(reason)


def write(path, data):
    with path.open("x", encoding="utf8") as stream:
        json.dump(data, stream, indent=2)


def proofs(plans, exe):
    verification = plans / "verification.json"
    proof = json.loads(verification.read_bytes())
    require(proof["executor"] == digest(exe) and proof["plans"] == inventory(plans) and
            proof["diagnostics"] == digest(plans / "verification.log") and
            set(proof["cases"]) == set(STRATEGIES), "Unverified executable or inputs")
    return proof, digest(verification)


def order(reverse):
    for i in range(len(ROLES)):
        roles = ROLES[i:] + ROLES[:i]
        yield from ((i, role) for role in (reversed(roles) if reverse else roles))


def parse(raw, expected):
    lines = raw.decode("utf8").splitlines()
    devices = [line for line in lines if line.startswith("device=")]
    require(len(devices) == 1 and "validation=0" in devices[0], "Device or validation changed")
    headers = [line for line in lines if line.startswith("build_ns=")]
    require(len(headers) == 1, "Missing table totals")
    counter = {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", headers[0])}
    require(set(counter) == {"build_ns", "draws", "writes", "late", "allocated", "peak", "upload"},
            "Incomplete descriptor accounting")
    require(counter["draws"] == expected["draws"] and
            counter["writes"] * 2 == expected["writes"] * 3 and
            counter["allocated"] * 2 == expected["descriptors"] * 3 and
            counter["late"] * 2 == expected["late"] * 3 and
            counter["upload"] > 0 and counter["peak"] > 0, "Changed material workload")
    rows = [line.split() for line in lines if line.startswith("frame ")]
    require(len(rows) == FRAMES and all(len(r) == 5 and int(r[1]) == i for i, r in enumerate(rows)),
            "Wrong measured frame count")
    data = dict(cpu=[int(r[2]) * 1e-6 for r in rows], wait=[int(r[3]) * 1e-6 for r in rows],
                gpu=[float(r[4]) for r in rows])
    summary = {"build_ns": counter.pop("build_ns")}
    for metric, values in data.items():
        require(all(math.isfinite(x) and x >= 0 for x in values), "Invalid duration")
        summary[metric+"_p50"] = median(values)
        summary[metric+"_p95"] = sorted(values)[math.ceil(.95 * len(values)) - 1]
    missed = sum(cpu + wait > 1000/90 for cpu, wait in zip(data["cpu"], data["wait"]))
    return dict(metrics=summary, counters=counter, device=devices[0], missed=missed)


def controls(raw, expected):
    rejected = {}
    for name, damaged, reason in (
        ("truncated", raw.split(b"frame 179 ")[0], "frame count"),
        ("allocation", raw.replace(b"allocated=", b"invalid="), "descriptor accounting"),
        ("validation", raw.replace(b"validation=0", b"validation=1"), "Device or validation"),
        ("workload", raw.replace(b"writes=", b"writes=11"), "material workload"),
    ):
        try:
            parse(damaged, expected)
        except ValueError as error:
            require(reason in str(error), "Unexpected rejection for "+name)
            rejected[name] = str(error)
        else:
            raise ValueError("Accepted invalid timing "+name)
    return rejected


def measure(exe, plans, out, reverse):
    proof, identity = proofs(plans, exe)
    out.mkdir(parents=True, exist_ok=False)
    records = []
    for i, (round_id, role) in enumerate(order(reverse)):
        key = role.rstrip("2")
        job = subprocess.run([exe, "--measure", plans / (key + ".ir.json")], cwd=out,
                             capture_output=True, timeout=30)
        if job.returncode:
            raise RuntimeError((key, job.returncode, job.stderr[-1200:]))
        data = parse(job.stdout, proof["cases"][key])
        log = out / f"{i:03d}.log"
        log.write_bytes(job.stdout)
        records.append(dict(round=round_id, role=role, sha256=digest(log), **data))
    require(proofs(plans, exe)[1] == identity, "Inputs changed during measurement")
    write(out / "measurements.json", dict(reverse=reverse, identity=identity, records=records,
          evaluator=digest(Path(__file__)), verifier=digest(Path(__file__).with_name("bindless.py"))))
    print(len(records), "processes,", len(records) * FRAMES, "timed frames")


def verify(exe, plans, normal, reverse, out):
    proof, identity = proofs(plans, exe)
    rounds, costs, hashes, misses = [], {}, [], {}
    device = None
    for root, flag in ((normal, False), (reverse, True)):
        manifest = root / "measurements.json"
        hashes.append(digest(manifest))
        results = json.loads(manifest.read_bytes())
        require(results["evaluator"] == digest(Path(__file__)) and
                results["verifier"] == digest(Path(__file__).with_name("bindless.py")), "Changed evaluator")
        sequence = list(order(flag))
        require(results["reverse"] == flag and results["identity"] == identity and
                len(sequence) == len(results["records"]), "Changed verification or order")
        for i, (number, role) in enumerate(sequence):
            if i % len(ROLES) == 0:
                rounds.append({})
            raw = (root / f"{i:03d}.log").read_bytes()
            key = role.rstrip("2")
            data = parse(raw, proof["cases"][key])
            expected = dict(round=number, role=role, sha256=hashlib.sha256(raw).hexdigest(), **data)
            require(expected == results["records"][i], "Changed timing log")
            device = device or data["device"]
            require(device == data["device"], "Different measured devices")
            require(costs.setdefault(key, data["counters"]) == data["counters"], "Changed workload between runs")
            misses[key] = misses.get(key, 0) + data["missed"]
            rounds[-1][role] = data["metrics"]
    values = {}
    for role in ROLES:
        values[role] = {k: median(r[role][k] for r in rounds) for k in rounds[0][role]}
    compared = {}
    for base in ("direct", "wide"):
        control_roles = [base, base+"2"]
        for role in STRATEGIES:
            if role == base:
                continue
            comparison = {}
            for metric in values[role]:
                pairs = [[r[c][metric] for c in control_roles] for r in rounds]
                noise = median(abs(a-b) for a, b in pairs)
                changes = [r[role][metric] - (a+b)/2 for r, (a,b) in zip(rounds, pairs)]
                comparison[metric] = dict(delta=median(changes), aa=noise, lower=sum(d < 0 for d in changes),
                                           forward=median(changes[:len(ROLES)]), reverse=median(changes[len(ROLES):]))
            compared[base+"-"+role] = comparison
    rejected = controls((normal / "000.log").read_bytes(), proof["cases"][ROLES[0]])
    summary = dict(verification=identity, measurements=hashes, device=device, rounds=len(rounds), rejected=rejected,
                   processes=len(rounds)*len(ROLES), frames=FRAMES*len(rounds)*len(ROLES),
                   counters=costs, over_90hz=misses, medians=values, paired=compared)
    write(out, summary)
    print(json.dumps(dict(costs=costs, misses=misses, medians=values), indent=2))


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--exe", required=True, type=Path)
    p.add_argument("--plans", required=True, type=Path)
    p.add_argument("--out", required=True, type=Path)
    mode = p.add_mutually_exclusive_group(required=True)
    mode.add_argument("--forward", action="store_true")
    mode.add_argument("--reverse", action="store_true")
    mode.add_argument("--verify", type=Path, nargs=2, metavar=("FORWARD", "REVERSE"))
    args = p.parse_args()
    if args.verify:
        verify(args.exe.resolve(), args.plans.resolve(), *args.verify, args.out)
    else:
        measure(args.exe.resolve(), args.plans.resolve(), args.out.resolve(), args.reverse)
