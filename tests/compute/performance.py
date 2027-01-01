"""Reproducible compute scaling. Prepare with validation, measure separately."""
import argparse
import csv
import hashlib
import json
import math
from pathlib import Path
import statistics
import struct

from playback import ROOT, TESTS, require, run

SIZES = (131, 1_048_579, 16_777_219)
SHAPES = {w*h*2:dict(width=w, height=h, layers=2) for w,h in [(97,53),(1920,1080),(3840,2160)]}
LAYOUTS = ('buffer','array')
FRAMES, WARMUP = 256, 32


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verify(path, count):
    with path.open("rb") as data:
        for first in range(0, count, 16384):
            end = min(first + 16384, count)
            expected = struct.pack(f"<{end-first}I", *(39*i+74 for i in range(first, end)))
            require(data.read(len(expected)) == expected, f"Mismatch at {first}..{end-1}")
        require(not data.read(1), "Unexpected trailing bytes")
    return digest(path)


def program_file(folder, layouts, index):
    return folder / (f"{LAYOUTS[index]}.ir.json" if layouts else "program.ir.json")


def graph_counts(layout, reference_slot_writes):
    # Images keep their layout transitions. The optional historical SSBO
    # control carried two redundant dependencies on its retired slot.
    if layout == "array" or reference_slot_writes:
        return dict(batches=2, barriers=3, compilations=2)
    return dict(batches=1, barriers=1, compilations=1)


def prepare(players, output, layouts=False, reference_slot_writes=False):
    for n in SHAPES if layouts else SIZES:
        folder = output / str(n)
        folder.mkdir(exist_ok=False, parents=True)
        checks = dict(players=[])
        if layouts:
            checks.update(layouts=LAYOUTS, shape=SHAPES[n], programs=[])
        else:
            size = folder / "capacity.txt"
            size.write_text(str(n), encoding="ascii")
            program = program_file(folder, layouts, 0)
            run("node", ROOT / "authoring/build.mjs", TESTS / "bandwidth.ts", "--out", program,
                "--asset", "capacity="+str(size))
            checks["program"] = digest(program)
        for index, player in enumerate(players):
            program = program_file(folder, layouts, index)
            if layouts:
                settings = folder / (LAYOUTS[index]+".json")
                settings.write_text(json.dumps(dict(SHAPES[n], layout=LAYOUTS[index])), encoding="ascii")
                run("node", ROOT / "authoring/build.mjs", TESTS / "texture_bandwidth.ts", "--out", program,
                    "--asset", "settings="+str(settings))
                checks["programs"].append(digest(program))
            dest = folder / f"check-{index}"
            log = run(player, "--headless", "--program", program, "--frames", 5, "--validate",
                      "--readback", dest, "--metrics", folder / f"check-{index}.csv", cwd=folder)
            (folder / f"check-{index}.log").write_text(log, encoding="utf8")
            require("Vulkan errors=0 warnings=0" in log, log)
            require("validation=1" in log, "Verification needs validation layers")
            reference = verify(dest / "values.bin", n)
            if index:
                require(checks["players"][0]["reference"]==reference, "Different verified bytes")
            with (folder/f"check-{index}.csv").open(encoding="utf-8-sig", newline="") as source:
                checkpoints = list(csv.DictReader(source))
            require([int(r["frame"]) for r in checkpoints]==list(range(5)), "Missing validation frames")
            # Frame 3 reuses slot zero. Frame 4 includes the requested export.
            expected = graph_counts(LAYOUTS[index] if layouts else None, reference_slot_writes and index == 0)
            require(all(int(checkpoints[3][k]) == v for k, v in expected.items()), checkpoints[3])
            peak = int(checkpoints[3]["peak_bytes"])
            require(peak>=n*4*6 and (layouts and index==1 or peak==n*4*6), "Unexpected footprint")
            checks["players"].append(dict(player=digest(player), reference=reference, peak_bytes=peak,
                                           csv=digest(folder/f"check-{index}.csv")))
            print(n, index, reference, flush=True)
        (folder / "validated.json").write_text(json.dumps(checks, indent=2)+"\n", encoding="utf8")


def distribution(samples):
    samples = sorted(samples)
    require(all(math.isfinite(t) and t >= 0 for t in samples), "Invalid duration")
    return dict(p50=statistics.median(samples), p95=samples[math.ceil(len(samples)*.95)-1],
                p99=samples[math.ceil(len(samples)*.99)-1], maximum=samples[-1],
                mean=statistics.fmean(samples))


def load_samples(path, n, profile, layout=None, peak=None, reference_slot_writes=False):
    with path.open(encoding="utf-8-sig", newline="") as source:
        rows = list(csv.DictReader(source))
    require([int(r["frame"]) for r in rows] == list(range(WARMUP, FRAMES)), path)
    expected = dict(tasks=2, allocations=6, peak_bytes=n*4*6, upload_bytes=0,
                    copy_bytes=0, fill_bytes=0, readback_bytes=0, **graph_counts(layout, reference_slot_writes))
    if layout is not None:
        # Actual optimal image tiling/alignment is device-specific. Lock the
        # peak established by independent validation, never the first timed row.
        require(peak is not None and peak>=n*4*6, "Missing validated allocation size")
        expected["peak_bytes"]=peak
        expected.update(image_views=6 if layout=="array" else 0,blit_pixels=0,resolve_pixels=0)
    for r in rows:
        require(all(int(r[key]) == value for key, value in expected.items()), r)
        require(int(r["cache_hits"])+int(r["compilations"]) == int(r["frame"])+1, r)
        require(bool(r["gpu_ms"]) == profile, r)
        # Excludes CSV output, query retrieval and admission. Observed completion
        # includes time between submission and host inspection of the fence.
        r["cpu_ms"] = sum(float(r[k]) for k in ("wait_ms", "prepare_ms", "record_ms", "submit_ms"))
    return rows


def measure(players, output, rounds, label, layouts=False, reference_slot_writes=False):
    directory = output / label
    directory.mkdir(exist_ok=False)
    manifest = dict(frames=FRAMES, warmup=WARMUP, rounds=rounds,
                    players=[dict(path=str(p), sha256=digest(p)) for p in players],
                    workloads={}, runs=[], reference_slot_writes=reference_slot_writes)
    results = {}
    if layouts:
        manifest.update(layouts=LAYOUTS, shapes=SHAPES)
    for n in SHAPES if layouts else SIZES:
        folder = output / str(n)
        programs = [program_file(folder,layouts,i) for i in range(2)]
        snapshots = [digest(p) for p in programs]
        manifest["workloads"][n] = snapshots if layouts else snapshots[0]
        checked = json.loads((folder / "validated.json").read_text(encoding="utf8"))
        if layouts:
            require(checked["layouts"]==list(LAYOUTS) and checked["shape"]==SHAPES[n], "Geometry changed")
            require(checked["programs"]==snapshots, "IR changed")
        else:
            require(checked["program"]==snapshots[0], "IR changed")
        require(len(checked["players"]) == len(players), "Player pair changed")
        for index, meta in enumerate(checked["players"]):
            require(meta["player"] == manifest["players"][index]["sha256"], "Player changed")
            if layouts or "csv" in meta:
                require(meta["csv"]==digest(folder/f"check-{index}.csv"), "Validation metrics changed")
            require(meta["reference"] == digest(folder / f"check-{index}" / "values.bin"), "Output changed")
        for profile in (False, True):
            mode = "gpu" if profile else "cpu"
            for r in range(rounds):
                for index in ((0, 1) if r % 2 == 0 else (1, 0)):
                    player = players[index]
                    program = programs[index]
                    require(snapshots[index] == digest(program), "Workload changed")
                    prefix = f"{n}-{mode}-{r}-{index}"
                    metrics = directory / (prefix+".csv")
                    log = run(player, "--headless", "--program", program, "--frames", FRAMES,
                              "--warmup", WARMUP, "--metrics", metrics,
                              *(["--profile"] if profile else []), cwd=directory)
                    (directory / (prefix+".log")).write_text(log, encoding="utf8")
                    require(f"compute frames={FRAMES} slots=3 submissions={FRAMES}" in log, log)
                    device = next(line for line in log.splitlines() if line.startswith("device="))
                    require(device == manifest.setdefault("device", device) and "validation=0" in device, log)
                    rows = load_samples(metrics, n, profile, LAYOUTS[index] if layouts else None,
                                        checked["players"][index].get("peak_bytes"),
                                        reference_slot_writes and index == 0)
                    if profile:
                        require(all(float(x["gpu_ms"]) > 0 for x in rows), metrics)
                    metrics_list = ["gpu_ms"] if profile else ["cpu_ms", "wait_ms", "prepare_ms",
                        "record_ms", "submit_ms", "observed_completion_ms"]
                    key = f"{n}-{mode}-{index}"
                    times = results.setdefault(key, {k: [] for k in metrics_list})
                    samples = {k: [float(row[k]) for row in rows] for k in metrics_list}
                    for k in metrics_list:
                        times[k].extend(samples[k])
                    manifest["runs"].append(dict(id=prefix, csv=digest(metrics), count=len(rows),
                        counters={k:int(rows[-1][k]) for k in ("tasks","batches","barriers","compilations",
                            "allocations","cache_hits","peak_bytes","upload_bytes","copy_bytes","fill_bytes",
                            "readback_bytes","image_views","view_hits","blit_pixels","resolve_pixels")
                                  if k in rows[-1]}, durations={k: distribution(v) for k, v in samples.items()}))
            for index in range(2):
                k = f"{n}-{mode}-{index}"
                print(k, distribution(results[k][mode+"_ms"]), flush=True)
    manifest["pooled"] = {k: {field: distribution(v) for field, v in record.items()}
                          for k, record in results.items()}
    (directory / "summary.json").write_text(json.dumps(manifest, indent=2)+"\n", encoding="utf8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    profile = parser.add_mutually_exclusive_group(required=True)
    profile.add_argument("--players", type=Path, nargs=2)
    profile.add_argument("--compare-layouts", type=Path, metavar="PLAYER",
                         help="Compare 2-layer uint textures and tightly packed SSBOs on the same player")
    parser.add_argument("--reference-slot-writes", action="store_true",
                        help="The first frozen player still writes retired-slot dependencies")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--prepare", action="store_true")
    parser.add_argument("--rounds", type=int, default=4)
    parser.add_argument("--label", default="timing")
    args = parser.parse_args()
    require(args.rounds >= 2 and args.rounds % 2 == 0, "Use balanced pairs")
    require(args.label.isidentifier(), "Use an identifier for --label")
    layouts = bool(args.compare_layouts)
    players = [p.resolve(strict=True) for p in ([args.compare_layouts]*2 if layouts else args.players)]
    output = args.output.resolve()
    if args.prepare:
        prepare(players, output, layouts, args.reference_slot_writes)
    else:
        measure(players, output, args.rounds, args.label, layouts, args.reference_slot_writes)


if __name__ == "__main__":
    main()
