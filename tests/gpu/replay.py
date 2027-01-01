"""Reopen complete device-study archives and compare fixed work across releases."""
import argparse
from copy import deepcopy
import json
from pathlib import Path
import sys

from geometry import run as geometry
from paired import digest, dump, require
from standard import pool

sys.path.insert(0, str(Path(__file__).resolve().parent / "transfers"))
import run as transfers
import stream as queues


def collect(root, tag, binaries, pool_base):
    def folder(name):
        return root / f"{name}-api{tag}"

    trial = binaries / "studio_transfer_study.exe"
    reuse = folder("pool")
    allocations = json.loads((reuse / "verification.json").read_bytes())
    pool.validate(allocations, dict(candidate=binaries / "studio_standard_pool.exe", base=pool_base),
                  reuse / "inputs")
    cases = dict(geometry=geometry.verified(binaries / "studio_geometry_study.exe", folder("geometry")),
                 transfers=transfers.reuse(trial, folder("transfers")),
                 queue=queues.verified(trial, folder("queue")), pool=allocations)
    return cases, {key: digest(folder(key) / "verification.json") for key in cases}


def fixed(cases):
    # Absolute device times vary. Each set of samples has already been
    # reconstructed by queues.verified. Keep its traffic and clock source.
    result = deepcopy(cases)
    for key in ("geometry", "transfers", "queue"):
        del result[key]["binary"]
    del result["pool"]["binaries"]["candidate"]
    for pair in result["queue"]["ticks"].values():
        for route in pair.values():
            del route["timestamps"], route["intervals"]
    return result


def compare(before, after):
    first, second = fixed(before), fixed(after)
    for key in first:
        require(first[key] == second[key], "Changed workload, image, capability or API evidence", key)
    return {key: dict(groups=len(data["api"]),
                      before=before[key].get("binary", before[key].get("binaries")),
                      after=data.get("binary", data.get("binaries")))
            for key, data in after.items()}


def counterexamples(before, after):
    failures = {}

    def reject(reason, edit):
        trial = deepcopy(after)
        edit(trial)
        try:
            compare(before, trial)
        except ValueError as error:
            failures[reason] = str(error)
        else:
            raise ValueError("Accepted altered evidence", reason)

    reject("mesh disabled", lambda t: t["geometry"]["api"].pop("64-mesh"))
    reject("wrong transfer size", lambda t: t["transfers"]["work"]["studio"].update(width=1))
    reject("lost extension", lambda t: t["transfers"]["api"]["small"]["ext"].update(calls={}))
    reject("missing fallback", lambda t: t["queue"]["disabled"]["api"].pop("without-transfer"))
    reject("changed clock", lambda t: t["queue"]["ticks"]["studio"]["transfer"].update(clock={}))
    reject("changed queue", lambda t: t["queue"]["ticks"]["dense"]["shared"].update(traffic={}))
    reject("different pool base", lambda t: t["pool"]["binaries"].update(base="invalid"))
    reject("published output", lambda t: t["pool"]["controls"]["published"].update(pixels="invalid"))
    return failures


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("before", "after"):
        parser.add_argument("--" + flag, nargs=3, metavar=("ROOT", "TAG", "BIN"), required=True,
                            help="Use ROOT/{geometry,transfers,queue,pool}-apiTAG and programs in BIN")
    parser.add_argument("--pool-base", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()

    def open_set(directory, tag, binaries):
        return collect(Path(directory), tag, Path(binaries), args.pool_base)

    prior, old = open_set(*args.before)
    current, new = open_set(*args.after)
    report = dict(before=old, after=new, studies=compare(prior, current),
                  rejected=counterexamples(prior, current))
    dump(args.out, report)
    print("Matched", {k: v["groups"] for k, v in report["studies"].items()},
          "Rejected", len(report["rejected"]))
