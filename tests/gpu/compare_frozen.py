"""Paired direct, delayed and staged camera reads on one studio workload."""
import argparse
import csv
import hashlib
import json
import math
from pathlib import Path
import re
import statistics as st

from compare_deferred import check, digest, measure, paired, schedule, snapshot


TOTAL, WARMUP, LAG, SIZE = 132, 24, 10, 320 * 180 * 8
SHOTS = [i for i in range(TOTAL) if i % 6 == 0 and i != 18 and i + LAG < TOTAL]
CASES = {"a": "immediate", "b": "delayed", "c": "chunked"}
FIELDS = ("interval", "elapsed", "wait", "work", "physics", "animation", "prepare",
          "submit", "gpu", "skin", "shadow", "scene", "copy", "output", "freeze", "replay")
COUNTS = ("read_bytes", "copy_bytes", "upload_bytes", "draws")


def runs(index, out):
    for pair, order in schedule(index["blocks"], orders=["aa", "ab", "cc", "ba", "cb", "ac", "bb", "bc", "ca"]):
        for i, case in enumerate(order):
            name = f"{pair}-{i}{case}"
            argv = [index["native"], str(Path(index["native"]).parent), index["cases"],
                    str(Path(index["output"]) / name), CASES[case]]
            if index.get("hd"):
                argv.append("--hd")
            yield pair, order, case, argv, out / name


def fixed_inputs(native, program):
    files = snapshot(native, program)
    if "compute" in json.loads(program.read_bytes()):
        folder = program.parent / ".studio"
        files["programAssets"] = {str(p.relative_to(folder)): digest(p)
                                  for p in folder.rglob("*") if p.is_file()}
    return files


def route_shape(program):
    plan = json.loads(program.read_bytes())["outputs"]
    target, = (t for t in plan["targets"] if t["name"] == "record")
    if target.get("layers", 1) == 1:
        return None
    reads = [r for r in plan["bindings"] if r["target"] == "record"]
    check(target["layers"] == 2 and len(reads) == 2 and {r["targetLayer"] for r in reads} == {0, 1} and
          len({r["pipeline"] for r in reads}) == 1 and all("depth" not in r for r in reads),
          "Expected full two-layer color readback")
    pipe, = (p for p in plan["pipelines"] if p["name"] == reads[0]["pipeline"])
    grouping = pipe.get("grouping", "auto")
    count = len(pipe["views"])
    check(pipe["samples"] == 4 and grouping in ("auto", "disabled", "strict") and
          count == (3 if grouping == "strict" else 2), "Changed stereo benchmark sampling or view count")
    if grouping == "strict":
        groups = pipe["groups"]
        check(sorted(len(g["views"]) for g in groups) == [1, 2] and
              all(any(r["view"] in g["views"] for r in reads) for g in groups),
              "A retained stereo benchmark must read both physical batches")
    return [2, count, 1 if grouping == "auto" else 2]


def run(native, cases, output, blocks, hd):
    program = cases / "camera-only.ir.json"
    manifest = {"native": str(native), "cases": str(cases), "output": str(output),
                "blocks": blocks, "fingerprints": fixed_inputs(native, program), "hd": hd,
                "extra": len(json.loads(program.read_bytes()).get("compute", {}).get("draws", []))}
    if route := route_shape(program):
        manifest["route"] = route
    measure(output, manifest, runs(manifest, output), lambda: fixed_inputs(native, program))


def summarize(folder, case, argv, extra, route=None):
    hd = argv[-1] == "--hd"
    size = 1920 * 1080 * 8 if hd else SIZE
    layers, views, batches = route or (1, 1, 1)
    shot = size * layers
    later = case != "a"
    chunked = case == "c"
    saved = json.loads((folder / "run.json").read_text(encoding="utf8"))
    check(saved["argv"] == argv, "Changed arguments")
    with (folder / "metrics.csv").open(encoding="utf8", newline="") as stream:
        raw = list(csv.DictReader(stream))
    check(len(raw) == TOTAL, "Unexpected frame count")
    log = (folder / "stdout.log").read_text(encoding="utf8", errors="replace")
    device = next(line for line in log.splitlines() if line.startswith("device="))
    marker = re.search(r"compare deferred=(\d) frames=(\d+) lag=(\d+) peak=(\d+) wall_ms=([.\d]+)", log)
    check(marker and tuple(map(int, marker.groups()[:3])) == (int(later) + int(chunked), TOTAL, LAG * later), log[-1500:])
    rows = [{k: float(v) if k in FIELDS else int(v) for k, v in row.items()} for row in raw]
    for i, r in enumerate(rows):
        should_shoot = i in SHOTS
        replay = later and i - LAG in SHOTS
        direct = should_shoot and not later
        check((r["frame"], r["version"], r["tick"]) == (i, (1 << 40) + i, 4 * i // 3), "World tick mismatch")
        full = replay and not chunked
        sun = full or (chunked and i - 3 in SHOTS)
        color = direct or full or (chunked and i - 7 in SHOTS)
        draws = 5 + 2 * extra + (2 + extra) * (sun + batches * color)
        check(r["views"] == 2 + views * direct and r["draws"] == draws, (i, r))
        check(r["pinned"] <= 6 and r["pending"] <= 3 and
              (r["reserved"] > 0) == (r["pending"] > 0), "Leaked snapshots")
        check((r["copy_bytes"] > 0) == (later and should_shoot), "Unexpected device capture copy")
        check(r["read_bytes"] == shot * (direct + replay) + size * (i + 1 == TOTAL), "Readback count mismatch")
        check(all(math.isfinite(r[k]) and r[k] >= 0 for k in FIELDS), "Invalid time series")
    if hd:
        items = re.findall(r"^payload (\d+\.rgba16f|eyes\.rgba8) (\d+) ([0-9a-f]{64})$", log, re.M)
        check(len(items) == len(SHOTS) + 1 and all(int(n) == (size if p == "eyes.rgba8" else shot) for p, n, _ in items),
              "Incomplete HD camera data")
        sensors = {int(Path(p).stem): d for p, _, d in items if p.endswith(".rgba16f")}
        display, = [d for p, _, d in items if p == "eyes.rgba8"]
    else:
        sensors = {int(p.stem): digest(p) for p in folder.glob("*.rgba16f") if p.stat().st_size == shot}
        eyes = (folder / "eyes.rgba8").read_bytes()
        check(len(eyes) == size and eyes[:size // 2] != eyes[size // 2:], "Missing stereo output")
        display = hashlib.sha256(eyes).hexdigest()
    check(sorted(sensors) == SHOTS, "Incomplete camera")
    series = [(r["version"], r["tick"], r["lower"], r["upper"], r["upload_bytes"]) for r in rows]
    key = {"state": hashlib.sha256(json.dumps(series).encode()).hexdigest(), "device": device,
           "shots": sensors, "display": display}
    timed = rows[WARMUP:]
    stats = {k: sum(r[k] for r in timed) for k in COUNTS}
    stats.update({"peak": int(marker[4]), "wall_ms": float(marker[5]), "process_ms": saved["elapsed_ms"],
                  "peak_pinned": max(r["pinned"] for r in rows),
                  "over": sum(r["interval"] > 1000 / 90 for r in timed)})
    def add(name, values):
        ordered = sorted(values)
        stats[name + "_p50"] = st.median(ordered)
        stats[name + "_p95"] = ordered[math.ceil(0.95 * len(ordered)) - 1]
    for k in FIELDS:
        add(k, (r[k] for r in timed))
    for name, offset in (("sample", 0), ("sun", 3), ("color", 7), ("later", LAG)):
        for k in ("gpu", "elapsed", "wait", "submit", "freeze", "replay"):
            add(name + "_" + k, (r[k] for r in timed if r["frame"] - offset in SHOTS))
    return key, stats


def report(out):
    manifest = json.loads((out / "manifest.json").read_text(encoding="utf8"))
    check(manifest["fingerprints"] == json.loads((out / "verified.json").read_text(encoding="utf8")),
          "Missing fixed-input verification")
    if "route" in manifest:
        program = Path(manifest["cases"]) / "camera-only.ir.json"
        check(fixed_inputs(Path(manifest["native"]), program) == manifest["fingerprints"] and
              route_shape(program) == manifest["route"], "Stereo benchmark plan or runtime changed")
    reference = None
    records = []
    for pair, order, case, argv, folder in runs(manifest, out):
        key, stats = summarize(folder, case, argv, manifest.get("extra", 0), manifest.get("route"))
        if reference is None:
            reference = key
        check(reference == key, f"World, graphics device or sample bytes differ in {folder.name}")
        records.append({"pair": pair, "order": order, "case": case, **stats})
    with (out / "runs.csv").open("w", newline="", encoding="utf8") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(records[0]))
        writer.writeheader()
        writer.writerows(records)
    cases, values, differences, orders = paired(records, list(stats), CASES)
    aggregate = {k: {m: sum(r[m] for r in group) for m in (*COUNTS, "over")} for k, group in cases.items()}
    summary = {**reference, "frames": len(records) * TOTAL, "timed": len(records) * (TOTAL - WARMUP),
               "cases": CASES, "aggregate": aggregate, "runs": values,
               "differences": differences, "orders": orders}
    (out / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf8")
    print(len(records), "processes", summary["timed"], "timed frames", "aggregate", aggregate)
    for pair, delta in differences.items():
        print(pair, "paired microseconds", {k: round(delta[k]["median"] * 1000, 2) for k in
              ("interval_p95", "submit_p95", "gpu_p50", "gpu_p95", "sample_gpu_p50", "later_gpu_p50",
               "sample_freeze_p50", "later_replay_p50")})


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native", type=Path)
    parser.add_argument("--cases", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--blocks", type=int, default=6)
    parser.add_argument("--hd", action="store_true", help="1920x1080 per eye and exposure, 1024 shadows")
    parser.add_argument("--verify", action="store_true")
    args = parser.parse_args()
    if not args.verify:
        if not args.native or not args.cases:
            parser.error("Specify the native test and case directory")
        run(args.native.resolve(), args.cases.resolve(), args.output.resolve(), args.blocks, args.hd)
    report(args.output.resolve())
