"""Validate ordinary and compact mapped allocations in one build on the same device."""
import argparse
import json
from pathlib import Path
import re
import subprocess

from pool_matrix import compare_matrix
from provider_stress import allocation_marks, check, digest, growth_profile, retained_reads

SCENES = ("rigid", "pad", "fluid", "both")


def fingerprint(exe):
    return {p.name: digest(p) for p in [exe, *exe.parent.glob("*.dll")]}


def parse(text, steps):
    devices = re.findall(r"^device=([^\r\n]+)", text, re.MULTILINE)
    check(len(devices) == 1, "Missing or duplicate device")
    snapshots = re.findall(r"pooled_snapshot tick=(\d+) sequence=(\d+) digest=(\d+)", text)
    check([int(s[0]) for s in snapshots] == list(range(11, 43)), "Incomplete rigid trajectory")
    if steps == 960:
        retained_reads(text)
    cases, rows = {}, {name: [] for name in SCENES}
    for mode, name, payload in re.findall(r"^growth(_profile)? mode=(\w+) ([^\r\n]+)", text, re.MULTILINE):
        values = {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", payload)}
        check(name in rows, "Unknown workload "+name)
        if mode:
            check(values["tick"] == len(rows[name]), "Discontinuous allocator profile")
            check(0 <= values["cached"] <= values["cached_reserved"] <= values["reserved"],
                  "Inconsistent mapped totals")
            rows[name].append(values)
        else:
            check(name not in cases and values["ticks"] == steps, "Wrong growth duration")
            cases[name] = values
    check(len(cases) == 4 and all(len(v) == steps+1 for v in rows.values()), "Incomplete allocator run")
    allocation_marks(text, cases, steps)
    growth_profile(text, cases, steps=steps)
    idle = {}
    for case, reserved, cached, blocks in re.findall(
            r"^mapped_retired mode=(\w+) reserved=(\d+) cached_reserved=(\d+) cached_blocks=(\d+)$",
            text, re.MULTILINE):
        reserved, cached, blocks = map(int, (reserved, cached, blocks))
        check(case in cases and case not in idle and cached <= reserved <= cases[case]["reserved"] and
              bool(cached) == bool(blocks), "Invalid mapped retirement "+case)
        idle[case] = dict(reserved=reserved, cached=cached, blocks=blocks)
    check(len(idle) == len(cases), "Incomplete mapped retirement")
    return devices[0], snapshots, cases, rows, idle


def compare(folder, mode):
    if mode.startswith("matrix"):
        return compare_matrix(folder, mode)
    steps = 74 if mode == "growth" else 960
    def read(name):
        return parse((folder/(name+".log")).read_text(encoding="utf8"), steps)
    driver, trajectory, baseline, before, old_idle = read("ordinary")
    other, repeated, compact, after, new_idle = read("compact")
    check(driver == other and trajectory == repeated, "Device or rigid trajectory changed")
    summary = {}
    for case in SCENES:
        old, new = baseline[case], compact[case]
        for key in ("binds", "initial", "logical", "peak_device", "submissions"):
            check(old[key] == new[key], f"{case} changed {key}")
        check(new_idle[case]["cached"] <= old_idle[case]["cached"] and
              new_idle[case]["reserved"] <= old_idle[case]["reserved"], "More memory after retirement "+case)
        peak = 0
        for a, b in zip(before[case], after[case], strict=True):
            for k in ("tick", "submits", "logical", "cached"):
                check(a[k] == b[k], f"{case} changed {k} at {a['tick']}")
            delta = b["reserved"]-a["reserved"]
            check(delta == b["cached_reserved"]-a["cached_reserved"],
                  "Device-only reservation changed "+case)
            check(delta <= 0, f"{case} committed more memory at tick {a['tick']}")
            peak = max(peak, delta)
        def retained(rows):
            return {k: rows[-1][k] for k in ("logical", "reserved", "cached", "cached_reserved", "cached_blocks")}
        summary[case] = dict(ordinary_idle=old_idle[case], compact_idle=new_idle[case],
                             ordinary=retained(before[case]), compact=retained(after[case]),
                             final_delta=after[case][-1]["reserved"]-before[case][-1]["reserved"],
                             peak_delta=new["reserved"]-old["reserved"], extra_peak=peak)
    return dict(device=driver, steps=steps, snapshots=len(trajectory), cases=summary,
                evidence={tag: digest(folder/(tag+".log")) for tag in ("ordinary", "compact")})


def run(args):
    args.out.mkdir(exist_ok=True, parents=True)
    inputs = fingerprint(args.exe)
    matrix = args.mode.startswith("matrix")
    commands = (("matrix", args.mode),) if matrix else (("ordinary", "default-"+args.mode), ("compact", args.mode))
    for name, command in commands:
        result = subprocess.run([args.exe, command], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=300 if matrix else 110, encoding="utf8", errors="replace")
        (args.out/(name+".log")).write_text(result.stdout, encoding="utf8")
        if result.returncode or name == "compact":
            print(result.stdout, end="")
        check(result.returncode == 0, f"{command} failed ({result.returncode})")
        check(fingerprint(args.exe) == inputs, "Storage executable or libraries changed")
    report = dict(inputs=inputs, **compare(args.out, args.mode))
    (args.out/"report.json").write_text(json.dumps(report, indent=2)+"\n", encoding="utf8")
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=("growth", "endurance", "matrix", "matrix-endurance"), required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--exe", type=Path)
    parser.add_argument("--verify", action="store_true")
    args = parser.parse_args()
    if args.verify:
        result = json.loads((args.out/"report.json").read_bytes())
        check(result == dict(inputs=result["inputs"], **compare(args.out, args.mode)), "Altered pool evidence")
        if args.exe:
            check(result["inputs"] == fingerprint(args.exe), "Changed storage binaries")
    else:
        check(args.exe is not None, "Missing storage executable")
        result = run(args)
    for name, data in result["cases"].items():
        print("mapped_comparison", name, json.dumps(data, sort_keys=True))
