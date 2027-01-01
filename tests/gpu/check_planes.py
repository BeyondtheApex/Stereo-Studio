"""Production file consumers pair linear RGB with the original view's Z."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import tempfile

from check_deferred import require, run
from check_scheduled import emitted
from check_writers import ROOT, SCENES


CASES = ("instant", "integrate", "all", "reference", "frozen", "no-exr")
GROUPS = ("array", "split", "strict")
VIEWS = tuple(f"{group}-{mode}" for group in GROUPS for mode in ("reference", "frozen"))


def build(node, folder, cases=CASES):
    for case in cases:
        key = folder / (case + ".txt")
        key.write_text(case, encoding="utf8")
        cmd = [node, "authoring/build.mjs", SCENES / "Planes.ts", "--asset", "case=" + str(key)]
        subprocess.run([*cmd, "--out", folder / (case + ".ir.json")], cwd=ROOT, check=True, timeout=90)
        if case in {"instant", "strict-frozen"}:
            subprocess.run([*cmd, "--types-only"], cwd=ROOT, check=True, timeout=90)


def scanlines(path, width, height, layers, paired, decode):
    # The writer's little-endian scanline subset stores one uncompressed
    # A,B,G,R[,Z] chunk per row and layer. Check the row coordinates, the
    # offset table and every pixel. The optional independent reader compares
    # these raw Z bytes with OpenEXR, including the part order.
    data = path.read_bytes()
    multi = layers > 1
    header = struct.Struct("<III" if multi else "<II")
    require(struct.unpack_from("<II", data) == (20000630, 0x1002 if multi else 2), path)
    width_bytes = width * (12 if paired else 8)
    base = len(data) - height * layers * (header.size + width_bytes)
    table = base - height * layers * 8
    require(table > 8, path)
    color, depth = [], []
    if decode:
        import OpenEXR
        file = OpenEXR.File(str(path), separate_channels=True)
        require(len(file.parts) == layers, path)
    for part in range(layers):
        pixels, z = [], []
        for y in range(height):
            index = part * height + y
            start = base + index * (header.size + width_bytes)
            require(struct.unpack_from("<Q", data, table + 8 * index)[0] == start, path)
            expected = (part, y, width_bytes) if multi else (y, width_bytes)
            require(header.unpack_from(data, start) == expected, path)
            start += header.size
            pixels.append(data[start:start + 8 * width])
            if paired:
                z.append(data[start + 8 * width:start + width_bytes])
        if decode:
            channels = file.parts[part].channels
            require(("Z" in channels) == paired, path)
            if paired:
                require(channels["Z"].pixels.tobytes() == b"".join(z), path)
        color.append(b"".join(pixels))
        if paired:
            values = memoryview(b"".join(z)).cast("f")
            require(all(.024 < v < 46 for v in values) and min(values) < 15 and
                    max(values) - min(values) > .025, (path, min(values), max(values)))
            depth.append(values)
    return color, depth


def verify_maps(planes):
    (rgb, z), (reverse, rz), (plain, _), (_, crop), (_, scale) = planes
    require(rgb == plain == list(reversed(reverse)) and rgb[0] != rgb[1], "color layer order")
    require(z == list(reversed(rz)) and z[0] != z[1], "depth layer order")
    # A completely filled source has no clear pixels. The uncovered area
    # of the destination uses normalized depth 1.0, independent of extrema.
    far = crop[0][0]
    require(abs(far - 45) < .005, ("clear distance", far))
    for y in range(180):
        row = crop[0][320 * y:320 * (y + 1)]
        if 2 <= y < 169:
            first = 320 * (y + 3) + 7
            require(row[3:306] == z[0][first:first + 303], ("crop", y))
            require(all(v == far for v in row[:3]) and all(v == far for v in row[306:]), ("border", y))
        else:
            require(all(v == far for v in row), ("clear", y))
    for y in range(58):
        first = 320 * (4 + 3 * y) + 5
        require(scale[0][104 * y:104 * (y + 1)] == z[1][first:first + 312:3], ("nearest scale", y))


def shots(folder, case, log, decode):
    frozen = case in {"reference", "frozen"}
    flags = [False, True, True, True, False] if frozen else [True, True, case == "all", True, True]
    if case.startswith("strict-"):
        flags.append(True)
    reads = sum(r["read_bytes"] for r in emitted(log, "gpu_outputs"))
    extra = emitted(log, "frozen_camera")
    if case == "frozen" or case.endswith("-frozen"):
        q, = extra
        jobs = 6 if frozen else 3
        deliveries = len(flags) * 3
        require(q["captured"] == q["drawn"] == jobs and q["deliveries"] == deliveries and
                q["joined"] == deliveries - jobs, q)
        require(not any(q[k] for k in ("rejected", "pending", "held_bytes", "undelivered", "cancelled")), q)
        reads += q["tail_read_bytes"]
    else:
        require(not extra, extra)
    inputs = []
    expected = 0
    for i, paired in enumerate(flags):
        manifest, = (folder / "shots" / f"output-{i}").rglob("manifest.jsonl")
        frames = [json.loads(line) for line in manifest.read_text(encoding="utf8").splitlines()]
        require(len(frames) == 3, (case, i, len(frames)))
        w, h = (104, 58) if i == 4 and not frozen else (320, 180)
        layers = 1 if frozen or i >= 3 else 2
        expected += w * h * layers * (12 if paired else 8) * len(frames)
        track = []
        for entry in frames:
            require(entry["status"] == "written" and entry["depthMeters"] == paired and
                    entry["files"] == ["linear.exr"] and
                    (entry["width"], entry["height"], entry["layers"]) == (w, h, layers), entry)
            require(("shutter" in entry) == (case == "integrate"), entry)
            path = manifest.parent / entry["path"] / "linear.exr"
            track.append((entry, path, scanlines(path, w, h, layers, paired, decode)))
        inputs.append(track)
    require(reads == expected, (case, reads, expected))
    proof = []
    for j, same_time in enumerate(zip(*inputs)):
        entries, paths, planes = zip(*same_time)
        stamp = [(e["frame"], e["version"], e["timing"]) for e in entries]
        require(stamp.count(stamp[0]) == len(stamp), (case, j, stamp))
        if frozen:
            require(planes[0][0] == planes[1][0] and planes[1] == planes[2], "later Z reader lost data")
            require(planes[3][0] == planes[4][0] and planes[0][0] != planes[4][0], "wrong source")
        else:
            verify_maps(planes[:5])
            if len(planes) == 6:
                require(all(planes[5][0][0] != x for x in planes[0][0]), "tripod inherited an eye")
        hashes = [hashlib.sha256(p.read_bytes()).hexdigest() for p in paths]
        z = [hashlib.sha256(v).hexdigest() for _, values in planes for v in values]
        proof.append(dict(timing=stamp[0], hashes=hashes, z=z))
    return dict(delivered=3 * len(flags), readBytes=reads, paired=3 * sum(flags), proof=proof, frozen=extra)


def check(args, out):
    cases = VIEWS if args.views else CASES
    programs = args.cases or out
    if not args.cases:
        build(args.node, programs, cases)
    report = {}
    for name in (cases if args.views else (*cases, "missing-depth")):
        case = "instant" if name == "missing-depth" else name
        folder = out / name
        folder.mkdir()
        cmd = [args.player, "--headless", "--validate", "--profile", "--size", "320x180", "--shadow", 256,
               "--fps", 90, "--rate", 120, "--pipeline-simulation", "--workers", 4,
               "--program", programs / (case + ".ir.json"), "--frames", 13, "--capture", folder / "shots",
               "--photo-every", 6, "--metrics", folder / "frames.csv"]
        if name in {"all", "missing-depth"}:
            cmd.append("--depth")
        if case == "integrate":
            cmd.append("--exact")
        if name in {"missing-depth", "no-exr"}:
            child = subprocess.run(list(map(str, cmd)), capture_output=True, encoding="utf8", errors="replace", timeout=90)
            log = child.stdout + child.stderr
            (folder / "player.log").write_text(log, encoding="utf8")
            message = "no bound depth" if name == "missing-depth" else "requires output.exr"
            require(child.returncode and message in log and not list(folder.rglob("manifest.jsonl")), log[-1300:])
            report[name] = dict(rejected=message)
            continue
        log = run(cmd, folder / "player.log")
        require("Vulkan errors=0 warnings=0" in log, log[-1200:])
        report[name] = shots(folder, name, log, args.decode)
        print(name, report[name]["readBytes"], flush=True)
    if args.views:
        for group in GROUPS:
            require(report[group+"-reference"]["proof"] == report[group+"-frozen"]["proof"],
                    f"{group} changed Z, RGB, timing or logical layer order")
    else:
        require(report["reference"]["proof"] == report["frozen"]["proof"], "frozen camera changed Z, RGB or timing")
        for raw, shutter in zip(report["instant"]["proof"], report["integrate"]["proof"]):
            require(raw["z"] == shutter["z"], "exposure used a non-anchor depth")
        require(any(a["hashes"] != b["hashes"] for a, b in zip(
            report["instant"]["proof"], report["integrate"]["proof"])), "exposure did not change RGB")
    (out / "summary.json").write_text(json.dumps(dict(openEXR=args.decode, cases=report), indent=2), encoding="utf8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--node", default="node")
    parser.add_argument("--views", action="store_true", help="compare routed MSAA shutter groups")
    parser.add_argument("--player", type=Path, required=True)
    parser.add_argument("--cases", type=Path)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--decode", action="store_true", help="read every file independently with OpenEXR")
    args = parser.parse_args()
    if args.out:
        args.out.mkdir(parents=True, exist_ok=False)
        check(args, args.out)
    else:
        with tempfile.TemporaryDirectory() as tmp:
            check(args, Path(tmp))
