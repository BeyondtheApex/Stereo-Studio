"""Small real controls for the native camera benchmark and its failure cases."""
import argparse
import copy
import csv
import json
from pathlib import Path
import subprocess
import tempfile

import camera_versions as versions
from compare_frozen import CASES, SHOTS, check, fixed_inputs, route_shape, summarize


def reject(function, *args):
    try:
        function(*args)
    except ValueError:
        return
    raise AssertionError("Accepted a corrupt camera comparison")


def check_shapes(native, cases, out):
    check(route_shape(cases / "camera-only.ir.json") is None, "Changed original mono control")
    first = None
    for name, route in (("auto", [2, 2, 1]), ("disabled", [2, 2, 2]), ("strict", [2, 3, 2])):
        source = cases / ("camera-" + name)
        path = source / "camera-only.ir.json"
        check(route_shape(path) == route, "Wrong batch plan")
        inputs = fixed_inputs(native, path)
        saved = None
        for case, mode in CASES.items():
            folder = out / (name + "-" + mode)
            folder.mkdir()
            argv = list(map(str, [native, native.parent, source, folder, mode]))
            rc, host, time = versions.run_process(argv, out, folder / "stdout.log", 90)
            check(not rc, (folder / "stdout.log").read_text(encoding="utf8", errors="replace")[-1500:])
            current = dict(argv=argv, host=host, elapsed_ms=time * 1000)
            receipt = folder / "run.json"
            versions.save(receipt, current)
            identity, stats = summarize(folder, case, argv, 0, route)
            check(len(identity["shots"]) == len(SHOTS), "Missing shutter")
            check(identity == (saved or identity), "Delay changed the world, camera or display")
            saved = identity
            values, work = versions.sample(folder, stats)
            check(values["cycles"] > 0 and work, "Incomplete timing")
            reject(summarize, folder, case, argv + ["--hd"], 0, route)
            reject(summarize, folder, case, argv, 0, [1, *route[1:]])
            if mode == "immediate":
                reject(summarize, folder, case, argv, 0, [2, route[1], 3-route[2]])
                bad = copy.deepcopy(current)
                bad["host"]["cycles"] = 0
                receipt.write_text(json.dumps(bad), encoding="utf8")
                reject(versions.sample, folder, stats)
                receipt.write_text(json.dumps(current), encoding="utf8")
            print(name, mode, work[:12], "shots", len(identity["shots"]))
        check(fixed_inputs(native, path) == inputs, "Inputs changed in a native control")
        with (folder / "metrics.csv").open(encoding="utf8") as stream:
            saved = {**saved, "state": [tuple(row[k] for k in ("version", "tick", "lower", "upper"))
                                        for row in csv.DictReader(stream)]}
        # One uniform block is uploaded per physical batch. The strict
        # per-plan comparison above already checked its byte identity.
        if first is None:
            first = saved
        elif name == "disabled":
            check(first == saved, "Ungrouped eyes differ from the paired reference")
        else:
            check(first["state"] == saved["state"] and first["display"] == saved["display"] and
                  first["shots"] != saved["shots"],
                  "Third camera was absent or changed the display")


def check_schedule(native, cases, out):
    reject(versions.pinned, {"A": str(native), "C": str(native)}, cases)
    original = versions.inputs(native, cases)["runtime"]
    current = {**original, native.name: "1" * 64}
    players = versions.trends.players
    players.check_components(dict(A=original, B=original, C=current), None)
    for name in original:
        if name != native.name:
            changed = {**current, name: "2" * 64}
            reject(players.check_components, dict(A=original, B=original, C=changed), None)
    spec = dict(protocol=1, output=str(out), cases=str(cases), cpu="test", machine={"model": "test"},
                paths={"A": str(native), "C": str(out / native.name)}, rounds=4, reverse=False)
    check(len(list(versions.schedule(spec, out))) == 42, "Missing warmup or measurement")
    reject(list, versions.schedule(dict(spec, rounds=2), out))
    reject(list, versions.schedule(dict(spec, reverse=2), out))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native", type=Path, required=True)
    parser.add_argument("--cases", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="camera-cost-") as folder:
        paths = args.native.resolve(), args.cases.resolve(), Path(folder)
        check_schedule(*paths)
        check_shapes(*paths)
