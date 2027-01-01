"""Check the evidence gate with in-memory mutations of a real renderer run."""
import argparse
from copy import deepcopy
import json
from pathlib import Path

from run import compare_builds, digest, dump, replay_samples, require, summary, validate


def mutations(source, verify, failures):
    original = verify(source)

    def reject(label, change):
        trial = deepcopy(source)
        change(trial)
        try:
            verify(trial)
        except ValueError as error:
            failures[label] = str(error)
        else:
            raise ValueError("Accepted changed evidence", label)
    return original, reject


def against_repeat(batch, groups, serial, steady):
    def reverse(rows):
        roles = dict(base="repeat", repeat="base", candidate="candidate")
        return [dict(row, role=roles[row["role"]]) for row in rows]

    report = summary(batch, {key: reverse(rows) for key, rows in groups.items()}, reverse(serial), steady)
    return {key: report[key] for key in ("comparisons", "serialGpu")}


def check(exe, verified, measured, base_exe=None, base_verified=None):
    require(bool(base_exe) == bool(base_verified), "Expected both reference executable and verification")
    source = verified / "verification.json"
    doc = json.loads(source.read_bytes())
    failures = {}
    _, reject = mutations(doc, lambda t: validate(t, exe, verified / "inputs"), failures)

    def omit_route(trial):
        for stage in ("api", "verify"):
            trial[stage].pop("full")

    def change_image(trial):
        trial["resize"][-1][1] = "invalid"

    def change_slot(trial):
        trial["resize"][-1][0] = "1"

    reject("last image", change_image)
    reject("last slot", change_slot)
    reject("missing image", lambda t: t["resize"].pop())
    reject("missing wait", lambda t: t["waits"].pop("update"))
    reject("unexpected poll", lambda t: t["waits"]["update"].update(polls=1))
    reject("missing route", omit_route)
    reject("unsupported route", lambda t: t["skipped"].append("full"))
    reject("missing capability", lambda t: t["controls"].pop("noRays"))
    reject("false rejection", lambda t: t["controls"].update(noIndex="rejected noIndex"))
    reject("wrong input", lambda t: t["plans"].update(direct="Indexed"))
    reject("wrong device", lambda t: t["verify"]["update"].update(device="other"))
    reject("wrong transfers", lambda t: t["api"]["update"]["costs"].update(uploaded=0))
    reject("missing trace", lambda t: t["api"]["full"]["calls"].pop("vkCmdTraceRaysKHR"))
    reject("wrong resolution", lambda t: t["verify"]["full"]["costs"].update(width=384))
    if "compat" in doc["api"]:
        reject("no version change", lambda t: t["api"].update(compat=t["api"]["update"]))
        reject("unequal version workloads", lambda t: t["api"]["compat"]["calls"].update(vkCmdDispatch=0))
    require(doc == json.loads(source.read_bytes()), "Original evidence changed")
    result = dict(verification=digest(source), rejected=failures)
    reference = compare_builds(doc, base_verified.resolve(), base_exe) if base_exe else None
    if reference and not measured:
        result["reference"] = reference["verification"]
    if measured:
        path = measured / "measurements.json"
        batch = json.loads(path.read_bytes())
        require(("reference" in batch) == bool(base_exe), "Expected matching reference arguments")

        def check_run(data):
            require(all(data[k] == v for k, v in doc.items()), "Measurement origin changed")
            if reference:
                # Relocated archives may have a different absolute source directory.
                require(all(data["reference"][k] == reference[k] for k in ("binary", "verification")),
                        "Changed reference executable or verification")
            return replay_samples(measured, data)

        samples, reject = mutations(batch, check_run, failures)
        result["measurements"] = digest(path)
        reject("short run", lambda t: t.update(frames=59))
        reject("reused samples", lambda t: t["runs"][0].update(folder=t["runs"][1]["folder"]))
        reject("wrong frame count", lambda t: t["runs"][0]["costs"].update(frames=1))
        reject("wrong timing device", lambda t: t["runs"][0].update(device="other"))
        reject("wrong samples", lambda t: t["runs"][0].update(table="invalid"))
        if reference:
            reject("wrong build", lambda t: t["runs"][0].update(binary="invalid"))
            reject("wrong baseline", lambda t: t["reference"].update(verification="invalid"))
            result["reference"] = reference["verification"]
        saved = measured / "summary.json"
        recomputed = summary(batch, *samples)
        _, reject = mutations(json.loads(saved.read_bytes()),
                              lambda t: require(t == recomputed, "Changed summary"), failures)
        reject("wrong aggregate", lambda t: t.update(frames=0))
        reject("missing paired costs", lambda t: t.update(comparisons={}))
        result["summary"] = digest(saved)
        result["againstRepeat"] = against_repeat(batch, *samples)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for field in ("exe", "verified", "out"):
        parser.add_argument("--" + field, type=Path, required=True)
    parser.add_argument("--measured", type=Path)
    parser.add_argument("--base-exe", type=Path)
    parser.add_argument("--base-verified", type=Path)
    args = parser.parse_args()
    report = check(args.exe, args.verified, args.measured, args.base_exe, args.base_verified)
    dump(args.out, report)
    print("Rejected", len(report["rejected"]), "altered records")
