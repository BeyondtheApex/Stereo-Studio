"""Counterbalanced old/old/new runs on previously admitted, byte-identical table workloads."""
import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import sys

from measure import GROUPS, KEYS, parse_log
from series import SIDES, check_run, inputs

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from paired import ORDERS, compare, digest, dump, execute, require, schedule

TABLES = GROUPS["tables"]
VERSIONS = ("base", "candidate")
NAMES = dict(reference="direct", candidate="indexed")


def read(path):
    return json.loads(path.read_bytes())


def device(log, validation):
    require(f"validation={int(validation)}" in log and
            "stereo images agree before and after" in log, "Missing device validation or image comparison")
    names = [s.split(" validation=")[0] for s in log.splitlines() if s.startswith("device=")]
    require(len(names) == 1, "Missing device name")
    return names[0]


def identify(options):
    binaries = {name: getattr(options, name).resolve(strict=True) for name in VERSIONS}
    versions = {name: digest(path) for name, path in binaries.items()}
    require(versions["base"] != versions["candidate"], "Expected two builds")
    return binaries, versions


def check_series(folder, prepared, plans, exe):
    # Older archives also measured visibility under the same manifest.
    meta = read(folder/"manifest.json")
    require(meta["executable"] == exe and meta["rounds"] >= 4, "Wrong binary or short series", folder)
    require({k:v for k,v in meta["plans"].items() if k.startswith("tables/")} == plans,
            "Table plans or shader modules changed", folder)
    checks = {}
    for case in TABLES:
        for i in range(meta["rounds"]):
            report = check_run(folder/f"run{i+1:02d}"/"tables"/case, prepared/"tables"/case)
            work = dict(device=report["device"], budgets=report["budgets"])
            require(checks.setdefault(case, work) == work, "Unexpected work change", folder, case)
    return checks


def verify(a, root, prepared):
    binaries, versions = identify(a)
    plans = inputs(prepared)
    require(plans and all(k.startswith("tables/") for k in plans), "Use a tables-only input folder")
    work = check_series(a.before, prepared, plans, versions["base"])
    require(work == check_series(a.after, prepared, plans, versions["candidate"]),
            "Device, allocation, upload, command or descriptor budgets changed")
    root.mkdir(parents=True)
    logs = {}
    for case in TABLES:
        for version in VERSIONS:
            target = root/"verify"/case/version
            text = execute([binaries[version], "--check", prepared/"tables"/case], target, "verify")
            require(text and device(text, True) == work[case]["device"], "Verification device changed", case)
            logs[f"{case}/{version}"] = digest(target/"run.log")
    require(versions == identify(a)[1] and plans == inputs(prepared), "Changed during validation")
    proof = dict(versions=versions, plans=plans, work=work, logs=logs,
                 before=digest(a.before/"manifest.json"), after=digest(a.after/"manifest.json"))
    if a.reverse_of:
        check_control(a.reverse_of, prepared, proof)
        proof["reverseOf"] = digest(a.reverse_of/"measurements.json")
    dump(root/"verified.json", proof)
    print("Verified", len(TABLES), "cases on both builds with", len(plans), "identical inputs")


def order(proof):
    rows = schedule([(case, "base", "candidate") for case in TABLES], len(ORDERS))
    return reversed(list(rows)) if "reverseOf" in proof else rows


def measure(a, root, prepared):
    binaries, versions = identify(a)
    proof = verified(root, prepared)
    require(versions == proof["versions"], "Unverified builds")
    (root/"timing").mkdir()
    records = []
    start = datetime.now(timezone.utc).isoformat()
    for i, (case, turn, role, version) in enumerate(order(proof)):
        target = root/"timing"/f"{i:03d}"
        text = execute([binaries[version], "--timing", prepared/"tables"/case], target, "time")
        require(text and device(text, False) == proof["work"][case]["device"], "Timing device changed", case)
        # Keep the same raw log name as the standard timestamp inventory.
        timing = (target/"run.log").rename(target/"timing.log")
        records.append(dict(case=case, turn=turn, role=role, version=version, log=digest(timing)))
    stop = datetime.now(timezone.utc).isoformat()
    require(versions == identify(a)[1] and proof == verified(root, prepared), "Changed during measurement")
    dump(root/"measurements.json", dict(start=start, stop=stop, runs=records, proof=digest(root/"verified.json")))
    print("Measured", len(records), "processes")


def verified(root, prepared):
    proof = read(root/"verified.json")
    require(inputs(prepared) == proof["plans"], "Changed inputs")
    for case in TABLES:
        for version in VERSIONS:
            file = root/"verify"/case/version/"run.log"
            require(digest(file) == proof["logs"][f"{case}/{version}"] and
                    device(file.read_text(encoding="utf8", errors="replace"), True) == proof["work"][case]["device"],
                    "Changed verification", file)
    return proof


def load_records(root, prepared):
    proof = verified(root, prepared)
    doc = read(root/"measurements.json")
    require(doc["proof"] == digest(root/"verified.json"), "Changed verification record")
    records = []
    for i, (slot, run) in enumerate(zip(order(proof), doc["runs"], strict=True)):
        case, turn, role, version = slot
        path = root/"timing"/f"{i:03d}"/"timing.log"
        require(run == dict(case=case, turn=turn, role=role, version=version, log=digest(path)),
                "Timing record, order or role changed", path)
        text = path.read_text(encoding="utf8", errors="replace")
        require(device(text, False) == proof["work"][case]["device"], "Device changed", path)
        trial = parse_log(case, prepared/"tables"/case, text)
        require(trial["budgets"] == proof["work"][case]["budgets"], "Work changed", path)
        for side in SIDES:
            records.append(dict(case=case+"/"+NAMES[side], turn=turn, role=role,
                                metrics={k:trial[side][k] for k in KEYS}))
    return proof, records


def check_control(folder, prepared, proof):
    require(folder, "Supply --reverse-of with the first measurement directory")
    control, rows = load_records(folder, prepared)
    require("reverseOf" not in control and all(
        proof[key] == control[key] for key in ("versions", "plans", "work", "before", "after")
    ), "Changed control builds, archived series or work")
    if "reverseOf" in proof:
        require(proof["reverseOf"] == digest(folder/"measurements.json"), "Wrong control measurements")
    return rows


def summarize(root, prepared, reverse_of):
    proof, rows = load_records(root, prepared)

    def report(file, records):
        deltas = compare(records, KEYS, measures=("median", "p95", "p99"))
        dump(root/file, dict(processes=len(records)//len(SIDES), pairsPerProcess=65, unit="ms",
                             versions=proof["versions"], comparisons=deltas))
        return deltas

    if "reverseOf" in proof:
        earlier = check_control(reverse_of, prepared, proof)
        report("summary.json", rows)
        combined = earlier + [dict(r, turn=r["turn"]+len(ORDERS)) for r in rows]
        deltas = report("combined.json", combined)
    else:
        require(not reverse_of, "A forward run cannot be combined as a reverse measurement")
        deltas = report("summary.json", rows)
    for key, result in deltas.items():
        print(key, *(f"{field} p95 Δ {result[field+'_p95']['delta']*1000:.2f} µs" for field in KEYS))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prepared", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    for key in ("base", "candidate", "before", "after"):
        parser.add_argument("--"+key, type=Path)
    parser.add_argument("--reverse-of", type=Path,
                        help="for verification and summary only, point at a complete forward run")
    parser.add_argument("mode", choices=("verify", "measure", "summarize"))
    args = parser.parse_args()
    if not __debug__:
        parser.error("Replaying the standard checks requires assertions")
    if args.mode != "summarize" and not (args.base and args.candidate):
        parser.error("Supply --base and --candidate executables")
    if args.mode == "verify" and not (args.before and args.after):
        parser.error("Supply --before and --after series directories")
    if args.mode == "measure" and args.reverse_of:
        parser.error("Order is fixed during verification")
    out, prepared = args.out.resolve(), args.prepared.resolve(strict=True)
    if args.mode == "verify":
        verify(args, out, prepared)
    elif args.mode == "measure":
        measure(args, out, prepared)
    else:
        summarize(out, prepared, args.reverse_of)
