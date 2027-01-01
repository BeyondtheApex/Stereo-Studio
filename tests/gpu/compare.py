"""Validate actual Vulkan output and optionally compare to a frozen player."""
import argparse
import csv
import hashlib
import json
import math
import os
import re
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[2]
CASES = {
    "rigid": ("authoring/studio.ir.json", []),
    "dynamic": ("authoring/studio.ir.json", ["--pad", "--fluid"]),
    "cast": ("creation/meeting.ir.json", []),
    "filters": ("creation/tidelight.ir.json", ["--samples", "4"]),
    "raw": ("creation/relay.ir.json", ["--depth", "--exact", "--photo-every", "5"]),
    "cpu": ("authoring/studio.ir.json", ["--cpu", "--samples", "1"]),
    "exposure": ("creation/filigree-hands.ir.json",
                 ["--time", "1.4", "--depth", "--exact", "--photo-every", "6"]),
}

def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()

def semantic_digest(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, allow_nan=False).encode()).hexdigest()


def capture_files(take: Path):
    # Validate and report nondeterministic writer durations separately. The complete
    # shutter, source times, exposure and image payloads stay in the equality check.
    hashes = {}
    durations = []
    stable = []
    raw = {f.relative_to(take).as_posix(): f for f in take.rglob("*") if f.is_file()}
    manifest = "manifest.jsonl"
    records = [json.loads(row) for row in raw[manifest].read_text(encoding="utf8").splitlines()]
    if not records or not any(f.suffix == ".exr" for f in raw.values()):
        raise RuntimeError("missing integrated exposures")
    for i, entry in enumerate(records):
        name = entry["path"] + "/frame.json"
        if entry != json.loads(raw[name].read_bytes()) or entry["index"] != i:
            raise RuntimeError(f"inconsistent capture manifest {name}")
        if (entry["status"] != "written" or entry["nonFiniteSamples"] or entry["invalidDepth"]
                or entry["eyes"] != ["left", "right"] or not entry["imageBytes"]):
            raise RuntimeError(f"invalid output {name}")
        for item in entry["files"]:
            if entry["path"] + "/" + item not in raw:
                raise RuntimeError(f"missing capture payload {item}")
        timing = {k: entry.pop(k) for k in ("queueMs", "admissionMs", "copyMs", "writeMs", "latencyMs")}
        if not all(math.isfinite(t) and t >= 0 for t in timing.values()):
            raise RuntimeError(f"invalid writer duration {name}")
        durations.append(timing)
        stable.append(entry)
        hashes[name] = semantic_digest(entry)
    hashes[manifest] = semantic_digest(stable)
    hashes.update({k: digest(f) for k, f in raw.items() if k not in hashes})
    return hashes, durations


def execute(args, case, label="player", *, source=None, batches=1, workload=None):
    directory = args.out / case / label
    directory.mkdir(parents=True)
    player = args.reference if label == "reference" else args.player
    program, extra = source or CASES[case]
    fps, rate, workers = (workload["fps"], workload["rate"], 0) if workload else (60, 120, 4)
    cmd = [player, "--program", program, "--headless", "--validate", "--prewarm",
           "--prewarm-frames", "--frames", str(args.frames), "--fps", str(fps), "--rate", str(rate),
           "--size", args.size, "--workers", str(workers), "--sequence", directory / "png",
           "--metrics", directory / "frame.csv", "--events", directory / "events.jsonl",
           "--views", directory / "views.csv", "--actors", directory / "actors.csv", *extra]
    if case in ("raw","exposure"):
        cmd.extend(["--capture", directory / "take"])
    else:
        cmd.append("--no-capture")
    env = dict(os.environ, STUDIO_GPU_TRACE="1")
    log = directory / "run.log"
    with log.open("wb") as f:
        result = subprocess.run(cmd, cwd=ROOT, env=env, stdout=f, stderr=subprocess.STDOUT, timeout=90)
    lines = log.read_text(encoding="utf8", errors="replace").splitlines()
    if result.returncode or not any(row.startswith("Vulkan errors=0 warnings=0 ") for row in lines):
        raise RuntimeError(f"{case}/{label} exit={result.returncode} {log}\n" + "\n".join(
            [line for line in lines if "[Vulkan]" in line][:2] + lines[-4:]))
    files = sorted((directory / "png").glob("*.png"))
    if len(files) != 2 * args.frames:
        raise RuntimeError(f"{case}/{label} expected {2*args.frames} display images, found {len(files)}")
    hashes = {f.name: digest(f) for f in files}
    for name in ("events.jsonl", "views.csv", "actors.csv"):
        hashes[name] = digest(directory / name)
    with (directory / "frame.csv").open(newline="", encoding="utf8") as stream:
        reader = csv.DictReader(stream)
        fields = [k for k in reader.fieldnames if not k.endswith("_ms") and k != "frame_start_ns"]
        rows = [{k: row[k] for k in fields} for row in reader]
    if not rows or sum(int(r["presented"]) for r in rows) != args.frames:
        raise RuntimeError("missing GPU metrics")
    hashes["counters"] = semantic_digest(rows)
    metadata = [row for row in lines if row.startswith(("device=", "raster_samples="))]
    if (len(metadata) != 1 + batches or "validation=1" not in metadata[0]):
        raise RuntimeError("missing GPU validation or sample count")
    hashes["device"] = semantic_digest(metadata)
    hashes["source"] = digest(ROOT / program)
    timings = []
    if case in ("raw","exposure"):
        take, = (directory / "take").glob("take-*")
        capture, timings = capture_files(take)
        hashes.update(capture)
    schedules = [dict(re.findall(r"(\w+)=([.\d]+)", row))
                 for row in lines if row.startswith("gpu_schedule ")]
    if label != "reference" and (not schedules or len([s for s in schedules if s["prime"] == "0"]) != len(rows)):
        raise RuntimeError(f"missing GPU schedules {case}/{label}")
    print(f"{case} {label} checked={len(hashes)}", flush=True)
    return {"exe": digest(player), "args": list(map(str, cmd)), "files": hashes,
            "writerMs": timings, "schedules": schedules}

def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--player", type=Path, required=True)
    ap.add_argument("--reference", type=Path)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--frames", type=int, default=12)
    ap.add_argument("--size", default="480x270")
    ap.add_argument("--cases", nargs="+", choices=CASES, default=list(CASES))
    args = ap.parse_args()
    args.player = args.player.resolve()
    if args.reference:
        args.reference = args.reference.resolve()
    args.out.mkdir(parents=True)
    data = {}
    for case in args.cases:
        group = data[case] = {"player": execute(args, case)}
        if args.reference:
            group["reference"] = execute(args, case, "reference")
            base, test = group["reference"]["files"], group["player"]["files"]
            mismatch = sorted(k for k in base.keys() | test.keys() if base.get(k) != test.get(k))
            if mismatch:
                raise RuntimeError(f"{case} differs from reference: {mismatch[:12]}")
        (args.out/"compare.json").write_text(json.dumps(data, indent=2), encoding="utf8")
    print("all requested checks passed")


if __name__ == "__main__":
    main()
