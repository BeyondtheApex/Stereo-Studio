"""Compare process starts and first handoffs on complete, relocated player installations.

The OS file cache is never cleared. A and B launch the same baseline file.
Only untimed witnesses request stereo PNGs. Keep these profiling rows separate
from steady-state frame times and from interactive edit measurements.
"""
import argparse
import json
import math
import os
from pathlib import Path
import statistics
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from performance import players, trends
from performance.host import HostCapture
from workloads import identity, read, require, sha, validate

FRAMES = 6
TIMES = "host admission platform device renderer world services until_frame frame_prepare frame_submit".split()
HOST = "wall_ms cpu_ms kernel_ms user_ms cycles peak_commit_bytes peak_working_set_bytes page_faults".split()
FIELDS = "frame tick version sim_steps presented draws render_upload_bytes".split()


def unique(log, prefix):
    value, = [s[len(prefix):] for s in log.splitlines() if s.startswith(prefix)]
    return value


def values(log, prefix):
    line = prefix + unique(log, prefix)
    return dict(pair.split("=", 1) for pair in line.split() if "=" in pair)


def finite(counters):
    require(all(type(s) in (int, float) and math.isfinite(s) and s >= 0 for s in counters.values()),
            "Missing or invalid first-frame counters")


def startup(log, extent, size, detailed):
    boot = json.loads(unique(log, "host_startup "))
    require(boot["render_extent"] == extent and boot["multiview_limit"] >= 2, boot)
    phases = {k + "_ms": boot[k + "_ms"] for k in TIMES}
    finite(phases)
    require(math.isclose(sum(phases.values()), boot["to_handoff_ms"], abs_tol=1e-6), boot)
    phases["to_handoff_ms"] = boot["to_handoff_ms"]
    parts = {}
    if detailed or "program" in boot:
        source = boot["program"]
        parts = {k: source[k] for k in ("read_ms", "json_ms", "typed_ms")}
        finite(parts)
        require(source["bytes"] == size and sum(parts.values()) <= phases["admission_ms"] + 1e-6,
                "IR bytes or nested admission times do not match the installation")
    return phases, parts


def inspect(folder, cfg, extent, host, source, tag, witness):
    log = (folder / "stdout.log").read_text(encoding="utf8", errors="replace")
    require("Vulkan errors=0 warnings=0" in log and "validation=0" in unique(log, "device="), log[-700:])
    counters, parts = startup(log, extent, source.stat().st_size, tag == "C")
    sample = {k: host[k] for k in HOST}
    finite(sample)
    require(all(sample[k] for k in ("wall_ms", "cpu_ms", "cycles", "peak_commit_bytes",
                                      "peak_working_set_bytes")), "Incomplete process counters")
    counters.update(sample)
    require(trends.interval(log, 0, FRAMES, {2}), "Missing interval around the first frames")
    interval = values(log, "host_interval ")
    for field in ("initial_resident_bytes", "initial_private_bytes", "final_resident_bytes",
                  "final_private_bytes", "main_cycles", "process_cycles"):
        counters[field] = int(interval[field])
    for point in ("loaded", "retired"):
        vma = values(log, "vma point=" + point + " ")
        for field in ("allocations", "allocation_bytes", "block_bytes", "local_bytes"):
            counters[point + "_" + field] = int(vma[field])
    asset = values(log, "asset_load_ms=")
    for field in ("asset_load_ms", "image_ms", "buffer_ms", "decode_room_ms", "buffer_submits",
                  "image_submits", "staging_peak_bytes", "staging_peak_allocated"):
        counters[field] = float(asset[field])
    finite(counters)
    rows = players.table(folder / "frame.csv", FRAMES)
    require(len(rows) == FRAMES and all(int(row["frame"]) == i and
            int(row["version"]) == (1 << 40) + i and int(row["presented"]) == 1 and
            (witness or int(row["render_readback_bytes"]) == 0) for i, row in enumerate(rows)),
            "Invalid frame sequence or extra readback")
    proof = dict(device=unique(log, "device="), quality=unique(log, "raster_samples="),
                 mesh=unique(log, "avatar_vertices="),
                 inputs={k: asset[k] for k in ("geometry_bytes", "texture_bytes",
                                                "buffer_copies", "image_copies")},
                 frames=[[int(row[k]) for k in FIELDS] for row in rows])
    require(int(values(log, "avatar_vertices=")["actors"]) == cfg["roles"], "Changed actor count")
    eyes = []
    if witness:
        eyes = [players.image_digest(folder / name, *extent) for name in ("eyes.png", "eyes-right.png")]
        require(eyes[0] != eyes[1], "Stereo witness contains two copies of one eye")
    return proof, eyes, counters, parts


def compare(arms):
    a, b, c = arms
    require(len(a) == len(b) == len(c) and len(a) >= 4, "Incomplete paired schedule")
    require(all(x.keys() == a[0].keys() for side in arms for x in side), "Missing phase")
    result = {}
    median = statistics.median
    for k in a[0]:
        x, y, z = ([row[k] for row in side] for side in arms)
        result[k] = dict(A=median(x), B=median(y), C=median(z), low=min(z), high=max(z),
                         paired=median(v-u for v, u in zip(z, x)),
                         twin=median(v-u for v, u in zip(z, y)),
                         controlMax=max(abs(u-v) for u, v in zip(x, y)),
                         up=sum(v > max(u, w) for u, w, v in zip(x, y, z)))
    return result

def invocation(exe, source, folder, cfg, settings, witness):
    argv = [str(exe), "--program", str(source), "--headless", "--size", settings["size"],
            "--fps", str(settings["fps"]), "--rate", str(settings["rate"]), "--workers", "0",
            "--frames", str(FRAMES), "--profile", "--no-capture", *cfg["flags"],
            "--metrics", str(folder / "frame.csv")]
    if witness:
        argv.extend(["--shot", str(folder / "eyes.png")])
    return argv


def capture(argv, root, folder):
    folder.mkdir()
    env = {k: v for k, v in os.environ.items() if k not in (
        "STUDIO_GPU_TRACE", "STUDIO_SUBMISSION_TRACE", "VK_LAYER_VALIDATE_SYNC", "VK_INSTANCE_LAYERS")}
    with (folder / "stdout.log").open("wb") as stream:
        with subprocess.Popen(argv, cwd=root, env=env, stdout=stream, stderr=subprocess.STDOUT) as proc:
            try:
                code = proc.wait(timeout=90)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
                raise
            require(code == 0, f"{folder.name} failed, see stdout.log")
            host = HostCapture(proc).result()
    dump(folder / "host.json", dict(argv=argv, host=host))


def dump(path, data):
    path.write_text(json.dumps(data, indent=2, allow_nan=False) + "\n", encoding="utf8")


def run(args):
    root = args.out.resolve()
    if not args.verify:
        require(args.reference and args.candidate and args.frozen, "Expected two players and frozen workloads")
        frozen = args.frozen.resolve()
        plan = validate(frozen)
        require(set(args.cases) <= set(plan["cases"]), "Unknown case")
        bins, _ = players.stage(root, args.reference.resolve(), args.candidate.resolve(), frozen, plan)
        data = dict(protocol=1, deployment="installed", players=bins, frames=FRAMES,
                    args=dict(cases=args.cases, reverse=args.reverse, rounds=args.rounds),
                    frozen=trends.source_path(frozen / "workload.json"), workload=identity(plan),
                    caseSources={k: plan["inputs"][plan["cases"][k]["path"]] for k in args.cases})
        players.installed(root, data, prepare=True)
        dump(root / "manifest.json", data)
    else:
        data = read(root / "manifest.json")
        plan = validate(trends.evidence_file(data["frozen"]).parent)
    require(data["protocol"] == 1 and data["workload"] == identity(plan) and data["frames"] == FRAMES,
            "Changed inputs")
    options = data["args"]
    cases = options["cases"]
    require(data["caseSources"] == {k: plan["inputs"][plan["cases"][k]["path"]] for k in cases},
            "IR changed")
    order = list(trends.schedule(cases, options["rounds"], reverse=options["reverse"]))
    players.check_staged(root, data["players"], None, plan)
    players.installed(root, data)
    settings = plan["settings"]
    extent = list(map(int, settings["size"].split("x")))
    results = {k: dict(rows=[], startup={}, detail={}) for k in cases}
    primes = [(k, s, -1) for k in cases for s in ("CA" if options["reverse"] else "AC")]
    for case, tag, rep in primes + order:
        witness = rep < 0
        cfg = plan["cases"][case]
        folder = root / f"{case}-{tag}-{'eyes' if witness else rep}"
        exe = players.launch_path(root, data, tag)
        source = root / cfg["path"]
        argv = invocation(exe, source, folder, cfg, settings, witness)
        if not args.verify:
            capture(argv, root, folder)
        record = read(folder / "host.json")
        require(record["argv"] == argv, "Changed invocation")
        proof, eyes, counters, parts = inspect(folder, cfg, extent, record["host"], source, tag, witness)
        case_data = results[case]
        require(proof == case_data.setdefault("proof", proof), f"Changed frame sequence in {folder.name}")
        if witness:
            require(eyes == case_data.setdefault("eyes", eyes), f"Different starting images in {case}")
            continue
        case_data["rows"].append(dict(tag=tag, rep=rep, counters=counters, ir=parts,
                                      hashes={k: sha(folder / k) for k in ("frame.csv", "stdout.log", "host.json")}))
        if not args.verify:
            print(folder.name, counters["to_handoff_ms"], "ms to first handoff", flush=True)
    for case, item in results.items():
        arms = [[r for r in item["rows"] if r["tag"] == tag] for tag in "ABC"]
        require(all([r["rep"] for r in arm] == list(range(options["rounds"])) for arm in arms),
                "Missing or reordered partners")
        metrics = compare([[r["counters"] for r in arm] for arm in arms])
        item["startup"] = metrics
        item["detail"] = {k: statistics.median(r["ir"][k] for r in arms[-1])
                          for k in arms[-1][0]["ir"]}
        print(case, "candidate", item["detail"], "paired shifts vs A/B, A-A maximum")
        for key in ("admission_ms", "to_handoff_ms", "cycles", "peak_commit_bytes", "peak_working_set_bytes"):
            m = metrics[key]
            print(key, *(round(m[s], 5) for s in ("C", "paired", "twin", "controlMax", "up")))
    players.check_staged(root, data["players"], None, plan)
    players.installed(root, data)
    sizes = {}
    for tag in "AC":
        exe = players.launch_path(root, data, tag)
        sizes[tag] = dict(executable=exe.stat().st_size, bin=sum((exe.parent / k).stat().st_size
                          for k in players.expected_files(data, tag)))
    summary = dict(manifest=sha(root / "manifest.json"), packages=sizes, results=results)
    if args.verify:
        require(summary == read(root / "verified.json"), "Raw counters or fingerprints changed")
    else:
        dump(root / "verified.json", summary)
    print("verified", len(order), "profiled starts and", len(primes), "stereo witnesses", sizes)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--reference", type=Path)
    cli.add_argument("--candidate", type=Path)
    cli.add_argument("--frozen", type=Path)
    cli.add_argument("--cases", nargs="+", default=["rigid", "mixed", "cast", "cast-16"])
    cli.add_argument("--rounds", type=int, default=4)
    cli.add_argument("--reverse", action="store_true")
    cli.add_argument("--out", type=Path, required=True)
    cli.add_argument("--verify", action="store_true")
    run(cli.parse_args())
