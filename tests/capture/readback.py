"""Exercise the real Vulkan camera, compare transfer volume and image bytes.

Requires trusted local builds. Uses headless Vulkan and no XR. All photos are
written to private temporary directories. Logs, hashes and metrics are retained.
"""
import argparse
import csv
import hashlib
import json
import math
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
# label, size per eye, presentations, stride, disk MiB/s, exact, depth
CASES = (
    ("exact", (800, 450), 13, 2, 0, True, True),
    ("dense", (320, 192), 24, 1, 32, True, True),
    ("color", (320, 192), 7, 1, 0, True, False),
    ("slow", (1280, 720), 30, 1, 64, False, True),
    ("regular", (1920, 1080), 48, 7, 0, False, True),
)


def check(ok, why):
    if not ok:
        raise ValueError(why)


def sha(file):
    h = hashlib.sha256()
    with file.open("rb") as stream:
        while data := stream.read(1 << 20):
            h.update(data)
    return h.hexdigest()


def p95(values):
    data = sorted(values)
    return data[math.ceil(len(data) * .95) - 1]


def exercise(case, exe, out, args, is_reference):
    name, (width, height), frames, stride, limit, exact, depth = case
    directory = out / name
    directory.mkdir(parents=True, exist_ok=False)
    size = f"{width}x{height}"
    per_exposure = width * height * (24 if depth else 16)
    hashes = {}
    with tempfile.TemporaryDirectory(dir=directory) as tmp:
        command = [exe, "--headless", "--program", args.program.resolve(), "--capture", tmp,
                   "--frames", str(frames), "--fps", "90", "--size", size, "--shadow", "1024",
                   "--samples", "4", "--metrics", "metrics.csv", "--profile", "--photo-every", str(stride)]
        if exact:
            command.append("--exact")
        if depth:
            command.append("--depth")
        if limit:
            command.extend(["--disk-mib-s", str(limit)])
        if args.validate:
            command.append("--validate")
        proc = subprocess.run(command, cwd=directory, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
        (directory / "player.log").write_bytes(proc.stdout)
        log = proc.stdout.decode("utf-8", errors="replace")
        check(proc.returncode == 0 and "Vulkan errors=0 warnings=0" in log, log[-1000:])
        manifest, = Path(tmp).glob("take-*/manifest.jsonl")
        (directory / "manifest.jsonl").write_bytes(manifest.read_bytes())
        entries = [json.loads(line) for line in manifest.read_text(encoding="utf-8").splitlines()]
        with (directory / "metrics.csv").open(encoding="utf-8", newline="") as f:
            rows = list(csv.DictReader(f))
        check(len(rows) == frames, "incomplete GPU timing retirement")
        photos = [row for row in rows if int(row["photo"])]
        expected = list(range(0, frames, stride))
        check(expected == [e["frame"] for e in entries] == [int(r["frame"]) for r in photos],
              "journal or GPU exposure order differs from plan")
        written = [e for e in entries if e["status"] == "written"]
        check(written and all(e["status"] in ("written", "dropped") for e in entries), "unexpected capture failure")
        skipped = 0
        for i, (entry, row) in enumerate(zip(entries, photos)):
            check(entry["index"] == i and entry["version"] == int(row["version"]) and
                  entry["timing"]["physicsTick"] == int(row["tick"]), "mixed frame metadata")
            transfer = int(row["render_readback_bytes"])
            check(transfer in (0, per_exposure), "unexpected readback volume")
            if not transfer:
                skipped += 1
                check(entry["status"] == "dropped" and entry["reason"] == "upstream readback unavailable",
                      "early rejection has no matching journal gap")
            if entry["status"] == "written":
                check(entry["depthMeters"] == depth and entry["eyes"] == ["left", "right"], "missing Z or eye")
                if exact:
                    folder = manifest.parent / entry["path"]
                    for file in entry["files"]:
                        hashes[f"{entry['frame']}/{file}"] = sha(folder / file)
        if exact:
            check(len(written) == len(entries), "exact capture dropped frames")
            (directory / "hashes.json").write_text(json.dumps(hashes, indent=2, sort_keys=True), encoding="utf-8")
        if args.decode:
            from verify import validate_take
            validate_take(manifest.parent)
    total = sum(int(r["render_readback_bytes"]) for r in rows)
    check(total == (len(entries) - skipped) * per_exposure, "GPU total disagrees with journal")
    peak = int(re.search(r"photos submitted=.* peak_bytes=(\d+)", log)[1])
    check(peak <= min(3 * per_exposure, 256 << 20), "pending byte limit exceeded")
    handoffs = re.search(r"handoffs=(\d+) handoff_bytes=(\d+) skipped_readbacks=(\d+)", log)
    if not is_reference:
        check(handoffs, "candidate did not report readback ownership")
        count, shared_bytes, early = map(int, handoffs.groups())
        check(count <= len(written) and shared_bytes == count * per_exposure and early == skipped,
              "slot handoff accounting mismatch")
        if args.require_handoff:
            check(count == len(written) and all(e["copyMs"] == 0 for e in written), "CPU fallback used")
        if name == "slow":
            check(skipped > 0, "slow disk did not exercise preflight rejection")
    report = dict(size=size, planned=len(entries), written=len(written), dropped=len(entries) - len(written),
                  skippedReadbacks=skipped, readbackBytes=total, peakPendingBytes=peak,
                  handoffs=int(handoffs[1]) if handoffs else 0,
                  timingP95Ms={key: p95(e[key] for e in written) for key in ("copyMs", "admissionMs", "writeMs")},
                  renderP95Ms={key: p95(float(row[key]) for row in rows[3:])
                               for key in ("frame_ms", "wait_ms", "gpu_ms", "read_ms")})
    (directory / "result.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(f"{out.name}/{name} {len(written)}/{len(entries)} written, {total} B read, {skipped} early skips")
    return report, hashes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", required=True, type=Path)
    parser.add_argument("--reference", type=Path, help="Earlier build of the same scene/shaders and capture formats")
    parser.add_argument("--program", type=Path, default=ROOT / "creation/relay.ir.json")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--validate", action="store_true")
    parser.add_argument("--decode", action="store_true", help="Also run verify.py with OpenEXR, rawpy, numpy and tifffile")
    parser.add_argument("--require-handoff", action="store_true", help="Only for cached, coherent readback memory")
    args = parser.parse_args()
    out = args.out.absolute()
    out.mkdir(parents=True, exist_ok=False)
    summary = {"engine": sha(args.engine), "program": sha(args.program), "candidate": {}}
    if args.reference:
        summary.update(referenceEngine=sha(args.reference), reference={})
    for case in CASES:
        report, hashes = exercise(case, args.engine.resolve(), out / "candidate", args, False)
        summary["candidate"][case[0]] = report
        if args.reference:
            original, before = exercise(case, args.reference.resolve(), out / "reference", args, True)
            summary["reference"][case[0]] = original
            check(hashes == before, f"{case[0]} changed exact captured image bytes")
            report["exactImagesCompared"] = len(hashes)
    (out / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
