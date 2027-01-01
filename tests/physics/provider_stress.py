"""Compare validated CPU/Direct snapshots, FEM and particle headers across solver deployments.

The validation layer and extra readers are diagnostic. Do not publish these
times in a release frame-time cohort. Use provider_cost.py for that comparison.
"""
import argparse
import csv
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

from compare_reads import check, digest, snapshot_rows
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from build_sdk import MODULES
from performance.host import HostCapture

PROVIDER = "studio_physx.dll"
READS = "studio_physics_reads.exe"
SCALE = "studio_physics_scale.exe"
SAMPLES = 8
FIXTURES = {
    "readers": (READS, []),
    "pad": (SCALE, ["--pad"]),
    "fluid": (SCALE, ["--fluid"]),
    "both": (SCALE, ["--pad", "--fluid"]),
}


def save(file, data):
    with file.open("x", encoding="utf-8") as stream:
        json.dump(data, stream, indent=2, allow_nan=False)
        stream.write("\n")


def payload(folder):
    return {file.name: digest(file) for file in folder.iterdir() if file.is_file()}


def command(program, options, count):
    flags = ["--validation", "--samples", str(count), "--csv", "samples.csv", *options]
    if program == SCALE:
        flags.extend(["--count", "256", "--loads", "--profile"])
    return flags


def capture(source, output, mode, count):
    directory = output / mode
    package = directory / "bin"
    package.mkdir(parents=True)
    for name in (*MODULES, READS, SCALE, *([PROVIDER] if mode == "module" else [])):
        shutil.copyfile(source / name, package / name)
    save(directory / "payload.json", payload(package))
    for name, (program, options) in FIXTURES.items():
        target = directory / name
        target.mkdir()
        flags = command(program, options, count)
        with (target / "stdout.log").open("xb") as log:
            with subprocess.Popen([package / program, *flags], cwd=target, stdout=log,
                                  stderr=subprocess.STDOUT, env=dict(os.environ, VK_LAYER_VALIDATE_SYNC="1")) as child:
                try:
                    status = child.wait(timeout=180)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.wait()
                    raise
                counters = HostCapture(child).result()
        check(status == 0, f"{mode}/{name} failed, see {target / 'stdout.log'}")
        save(target / "run.json", dict(program=program, flags=flags, counters=counters,
                                      samples=digest(target / "samples.csv"), log=digest(target / "stdout.log")))


def scale(folder, name, log, count):
    with (folder / "samples.csv").open(newline="", encoding="utf8") as stream:
        rows = list(csv.DictReader(stream))
    check(len(rows) == count, f"Incorrect scale sweep {folder}")
    state = []
    for i, row in enumerate(rows):
        check((row["mode"], row["count"], row["loads"], int(row["tick"])) == (name, "256", "1", i+32),
              f"Changed load {folder}")
        check(all(math.isfinite(float(v)) and float(v) >= 0 for k, v in row.items() if k.endswith("_ms")),
              f"Invalid scale diagnostics {folder}")
        state.append([i+32, int(row["pairs"]), int(row["bytes"])])
    matches = re.search(r"\bbytes=(\d+) sdk=(\d+) gpu_us=(\d+) wait_us=(\d+)", log)
    check(matches and int(matches[2]) > 0 and int(matches[3]) > 0, "No profiled solver work")
    return dict(headers=state, peakBytes=int(matches[1]), submissions=int(matches[2]))


def compare_growth_history(directory, report):
    check((directory / "ref.txt").read_text(encoding="utf-8-sig").strip() ==
          "06303a96d22734de94e3ec2f1229e332e6e57489", "Unexpected R48 build")
    source = directory / "4097-091/allocations.csv"
    with source.open(encoding="utf-8-sig", newline="") as stream:
        rows = list(csv.DictReader(stream))
    check([int(r["tick"]) for r in rows] == list(range(1, 42)), "Missing R48 allocation intervals")
    original = {int(r["tick"]): int(r["binds"]) for r in rows if int(r["binds"])}
    old = sum(int(r["allocations"]) for r in rows)
    markers = re.findall(r"growth_step mode=rigid tick=(\d+) binds=(\d+) alloc=(\d+) free=(\d+)",
                         report.read_text(encoding="utf-8-sig"))
    current = {int(t): int(b) for t, b, _, _ in markers if int(t) <= 41 and int(b)}
    allocated = sum(int(a) for t, _, a, _ in markers if int(t) <= 41)
    freed = sum(int(f) for t, _, _, f in markers if int(t) <= 41)
    check(current == original and allocated <= 1 and allocated < old and freed == 0,
          f"Different R48 allocation sequence or no reduction: {original}, {current}, {allocated}, {freed}")
    print("R48", digest(source), "ticks 1..41", sum(current.values()), "identical binds",
          old, "original allocations,", allocated, "pooled allocations,", freed, "frees")


def compare_history(output, rows):
    folder = output / "r48"
    result = {}
    for n in (1025, 4097):
        file = folder / f"{n}-091.csv"
        with file.open(encoding="utf-8-sig", newline="") as stream:
            archived = [(int(r["tick"]), int(r["sequence"]), int(r["digest"])) for r in csv.DictReader(stream)
                        if r["backend"] == "direct" and int(r["bodies"]) == n]
        check([t for t, _, _ in archived] == list(range(11, 43)), f"Incomplete R48 history: {file}")
        actual = [(tick, sequence, state) for mode, size, _, tick, sequence, state in rows
                  if mode == "direct" and size == n and tick <= 42]
        check(archived == actual, f"Archived Direct snapshots changed for {n} bodies")
        result[str(n)] = dict(archive=digest(file), matched=len(archived))
        print(n, "bodies R48: ticks 11..42 match")
    return result


def growth_profile(log, cases, *, steps=74):
    pattern = (r"growth_profile mode=(\w+) tick=(\d+) submits=(\d+) timed=(\d+) gpu_ns=(\d+) "
               r"wait_ns=(\d+) private_bytes=(\d+) logical=(\d+) reserved=(\d+)")
    data = {name: [] for name in cases}
    for name, *values in re.findall(pattern, log):
        check(name in cases, f"Unknown growth profile {name}")
        data[name].append(tuple(map(int, values)))
    result = {}
    for name, samples in data.items():
        check([s[0] for s in samples] == list(range(steps+1)), f"Incomplete growth profile for {name}")
        ticks, submissions, timed, gpu, wait, private, logical, reserved = zip(*samples)
        summary = cases[name]
        check(0 < timed[0] == submissions[0] and submissions[-1] == summary["submissions"] and
              logical[0] == summary["initial"] and
              max(logical) == summary["logical"] and max(reserved) == summary["reserved"],
              f"Growth and counter summaries differ for {name}")
        check(all(p > 0 and 0 < used <= held for p, used, held in zip(private, logical, reserved)),
              f"Invalid process or pool size in {name}")
        gpu_us, wait_us = [], []
        for tick in ticks[1:]:
            before = tick-1
            check(submissions[tick] > submissions[before] and
                  submissions[tick]-submissions[before] == timed[tick]-timed[before] and
                  gpu[tick] > gpu[before] and wait[tick] >= wait[before],
                  f"Missing SDK timestamps or regressing counters in {name} at tick {tick}")
            if tick >= 11:
                gpu_us.append((gpu[tick]-gpu[before])/1000)
                wait_us.append((wait[tick]-wait[before])/1000)

        def stats(values):
            ordered = sorted(values)
            check(len(ordered) == steps-10, f"Expected ticks 11 through {steps}")
            return {f"p{p}": ordered[math.ceil(p * len(ordered) / 100)-1] for p in (50, 95, 99)}

        result[name] = dict(first=11, last=steps, gpuUs=stats(gpu_us), waitUs=stats(wait_us),
                            gpuPeakTick=11+gpu_us.index(max(gpu_us)), waitPeakTick=11+wait_us.index(max(wait_us)),
                            timed=timed[-1]-timed[10], privateInitial=private[0], privatePeak=max(private),
                            privateFinal=private[-1], reservedPeak=max(reserved), logicalPeak=max(logical))
        if "cached_reserved=" in log or steps == 960:
            cache = [tuple(map(int,row)) for row in re.findall(
                rf"growth_profile mode={name} tick=(\d+) [^\r\n]* cached=(\d+) cached_reserved=(\d+) cached_blocks=(\d+)", log)]
            check([row[0] for row in cache] == list(ticks), f"Incomplete cached storage for {name}")
            for tick, used, held, blocks in cache:
                check(used <= logical[tick] and used <= held <= reserved[tick] and bool(blocks) == bool(held),
                      f"Invalid cached storage in {name} at tick {tick}")
            result[name]["cached"] = dict(usedPeak=max(r[1] for r in cache), reservedPeak=max(r[2] for r in cache),
                                          blocksPeak=max(r[3] for r in cache))

    return result


def retained_reads(log):
    expected = {"rigid": (4097, 0, 0), "pad": (256, 143, 0),
                "fluid": (256, 0, 414), "both": (256, 143, 414)}
    seen = {key: [] for key in expected}
    for name, tick, pose, pad, fluid in re.findall(
            r"held_read mode=(\w+) tick=(\d+) pose=(\d+) pad=(\d+) fluid=(\d+)", log):
        check(name in expected, f"Unknown retained publication {name}")
        count, vertices, particles = expected[name]
        check((int(pose), int(pad), int(fluid)) == (112+28*count, vertices, particles),
              f"Changed publication sizes in {name}")
        seen[name].append(int(tick))
    check(all(ticks == list(range(120,961,120)) for ticks in seen.values()), "Missing or duplicate retained read")
    return seen


def allocation_marks(log, cases, steps):
    for name, totals in cases.items():
        markers = re.findall(rf"growth_step mode={name} tick=(\d+) binds=(\d+) alloc=(\d+) free=(\d+)", log)
        ticks = [int(row[0]) for row in markers]
        check(ticks == sorted(set(ticks)) and {50, 66}.issubset(ticks) and 1 <= ticks[0] <= ticks[-1] <= steps,
              f"Missing or duplicate allocation samples for {name}")
        # Compare allocation counts only for this dedicated, same-host workload.
        limit = (6 if steps == 960 else 1) if name == "rigid" else 0
        check(totals["free"] == 0 and totals["alloc"] <= limit,
              f"Additional whole-block allocations or frees for {name}")
        check(not any(int(a) or int(f) for t, _, a, f in markers if int(t) in (50, 66)),
              f"Unexpected allocation at a monitored tick for {name}")
        for index, field in enumerate(("binds", "alloc", "free"), 1):
            check(sum(int(row[index]) for row in markers) == totals[field],
                  f"Lost {name} allocation details for {field}")


def compare_pool(file, rows, device=None, *, steps=74):
    check(steps in (74, 960), "Unknown diagnostic duration")
    log = file.read_text(encoding="utf-8-sig", errors="replace")
    check("100% tests passed" in log, f"Incomplete allocator validation in {file}")
    if device is not None:
        observed_devices = set(re.findall(r"^(?:[ \t]*\d+:[ \t]*)?(device=[^\r\n]+)$", log, re.MULTILINE))
        check(observed_devices == {device}, f"Different allocator device or validation mode in {file}")
    observed = [[int(v) for v in row] for row in
                re.findall(r"pooled_snapshot tick=(\d+) sequence=(\d+) digest=(\d+)", log)]
    expected = [[tick, sequence, state] for mode, size, _, tick, sequence, state in rows
                if mode == "direct" and size == 4097 and tick <= 42]
    check(len(observed) == 32 and observed == expected, "Suballocation changed the Direct snapshots")
    cases = {}
    for name, payload in re.findall(r"growth mode=(\w+) ([^\r\n]+)", log):
        values = {key: int(value) for key, value in re.findall(r"(\w+)=(\d+)", payload)}
        check(name not in cases and values["ticks"] == steps and values["submissions"] > 0 and
              0 < values["initial"] <= values["logical"] <= values["reserved"], f"Invalid growth case {name}")
        cases[name] = values
    check(set(cases) == {"rigid", "pad", "fluid", "both"}, "Missing allocator growth case")
    allocation_marks(log, cases, steps)
    print("VMA: all 32 Direct snapshots match and four growth sweeps completed")
    result = dict(log=digest(file), matched=len(observed), cases=cases)
    if steps == 960:
        result["retained"] = retained_reads(log)
    if "growth_profile" in log or steps == 960:
        result["profile"] = growth_profile(log, cases, steps=steps)
    return result


def replay(output, count):
    result = dict(fingerprints={}, fixtures={}, processes={})
    for mode in ("reference", "builtin", "module"):
        directory = output / mode
        package = payload(directory / "bin")
        check(package == json.loads((directory / "payload.json").read_bytes()), f"Modified binaries {mode}")
        check((PROVIDER in package) == (mode == "module"), f"Wrong registration {mode}")
        sdk = {k: package[k] for k in MODULES}
        check(result.setdefault("sdk", sdk) == sdk, "Different SDK")
        result["fingerprints"][mode] = package
        result["processes"][mode] = {}
        for name, (program, flags) in FIXTURES.items():
            folder = directory / name
            data = json.loads((folder / "run.json").read_bytes())
            check(data["samples"] == digest(folder / "samples.csv") and
                  data["log"] == digest(folder / "stdout.log"), "Changed proof")
            check(data["program"] == program and data["flags"] == command(program, flags, count),
                  f"Wrong command or sample count in {mode}/{name}")
            counters = data["counters"]
            check(counters["peak_working_set_bytes"] > 0 and counters["peak_commit_bytes"] > 0 and
                  counters["cycles"] > 0, "Missing host diagnostics")
            lines = (folder / "stdout.log").read_text(encoding="utf8", errors="replace").splitlines()
            device, = [line for line in lines if line.startswith("device=")]
            check(" validation=1 " in device and result.setdefault("device", device) == device, "Different device")
            if name == "readers":
                check(lines[-1] == "PASS snapshot requests", "Unfinished reader test")
                state, _ = snapshot_rows(folder, count)
            else:
                state = scale(folder, name, "\n".join(lines), count)
            check(result["fixtures"].setdefault(name, state) == state, f"{mode}/{name} changed solver outputs")
            result["processes"][mode][name] = counters
            print(mode, name, "peak private MiB", round(counters["peak_commit_bytes"]/2**20, 1), flush=True)
    if (output / "pool.log").is_file():
        result["pool"] = compare_pool(output / "pool.log", result["fixtures"]["readers"], result["device"])
    if (output / "r48").is_dir():
        result["r48"] = compare_history(output, result["fixtures"]["readers"])
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--verify", action="store_true")
    parser.add_argument("--pool-log", type=Path,
                        help="verbose studio.physics.storage_growth CTest log, compare a new run with --verify")
    parser.add_argument("--endurance-log", type=Path, help="Also verify a separate 960-step storage_endurance log")
    parser.add_argument("--r48", type=Path, help="archive containing 1025-091 and 4097-091 timing CSVs")
    parser.add_argument("--samples", type=int,
                        help="8..64 per case, 64 includes solver ticks 50 and 66")
    for mode in ("reference", "builtin", "module"):
        parser.add_argument("--" + mode, type=Path)
    args = parser.parse_args()
    check(not args.endurance_log or args.verify and args.pool_log,
          "Use --endurance-log with --verify and the original 74-step --pool-log")
    target = args.out.resolve()
    expected = json.loads((target / "summary.json").read_bytes()) if args.verify else None
    count = args.samples
    if count is None:
        count = len(expected["fixtures"]["pad"]["headers"]) if expected else SAMPLES
    check(SAMPLES <= count <= 64, "Use 8..64 samples per case")
    if args.verify:
        check(replay(target, count) == expected, "Changed summary")
        if args.r48 and "pool" in expected:
            compare_growth_history(args.r48, target / "pool.log")
        if args.pool_log:
            current = compare_pool(args.pool_log, expected["fixtures"]["readers"], expected["device"])
            check("profile" in current, "Need per-step SDK and process samples from the current build")
            if args.r48:
                compare_growth_history(args.r48, args.pool_log)
            if args.endurance_log:
                current["endurance"] = compare_pool(args.endurance_log, expected["fixtures"]["readers"],
                                                     expected["device"], steps=960)
            print(json.dumps(current, indent=2, allow_nan=False))
        return
    check(args.reference and args.builtin and args.module, "Supply three build src/physics directories")
    target.mkdir(parents=True, exist_ok=False)
    if args.pool_log:
        check(count >= 32, "Use at least 32 samples for a pool comparison")
        shutil.copyfile(args.pool_log, target / "pool.log")
    if args.r48:
        check(count >= 32 and (args.r48 / "ref.txt").read_text(encoding="utf-8-sig").strip() ==
              "06303a96d22734de94e3ec2f1229e332e6e57489", "Expected the R48 capture and >=32 samples")
        folder = target / "r48"
        folder.mkdir()
        for n in (1025, 4097):
            shutil.copyfile(args.r48 / f"{n}-091/timings.csv", folder / f"{n}-091.csv")
    for mode in ("reference", "builtin", "module"):
        capture(getattr(args, mode), target, mode, count)
    save(target / "summary.json", replay(target, count))
    if args.r48 and args.pool_log:
        compare_growth_history(args.r48, target / "pool.log")


if __name__ == "__main__":
    main()
