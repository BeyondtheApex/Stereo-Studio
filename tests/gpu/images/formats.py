"""Check packed image formats on the SDK, the renderer and the integrated host."""
from copy import deepcopy
import csv
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]


def run(*args, out, reject=False):
    p = subprocess.run(args, cwd=out, capture_output=True, text=True, timeout=75,
                       encoding="utf8", errors="replace")
    if p.returncode != int(reject):
        raise AssertionError((args, p.returncode, p.stdout[-2000:], p.stderr[-2000:]))
    if reject:
        if not p.stderr.strip():
            raise AssertionError(("Missing diagnostic", args))
        return p.stderr.strip().splitlines()[0]
    return p.stdout


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def controls(node, admit, out, docs):
    damaged = out / "invalid.ir.json"
    diagnostics = {}
    for name, patch in (
        ("coverage", dict(initial=[0, 0, 256])),
        ("classes", dict(initial=[0] * 4)),
        ("bc5-unorm", dict(initial=[0] * 15)),
        ("bc6h-sfloat", dict(initial=[0] * 17)),
        ("bc7-srgb", dict(semantic="data")),
        ("bc7-unorm", dict(samples=2)),
        ("radiance", dict(format="bc7-unorm")),
        ("edges", dict(format="bc5-snorm")),
        ("motion", dict(format="rgba16-float")),
        ("distance", dict(format="r32-uint")),
        ("copied", dict(format="bc5-unorm")),
    ):
        changed = deepcopy(docs["Formats"])
        next(r for r in changed["resources"] if r["name"] == name).update(patch)
        damaged.write_text(json.dumps(changed), encoding="utf8")
        diagnostics[name] = [run(node, ROOT / "authoring/build.mjs", "--renderer", "--verify", damaged,
                                 out=out, reject=True),
                             run(admit, "--check", damaged, out=out, reject=True)]
    damaged.unlink()
    return diagnostics


def application(player, out):
    readings = out / "readback"
    log = run(player, "--headless", "--validate", "--profile", "--frames", "5", "--fps", "90",
              "--metrics", out / "host.csv", "--readback", readings, "--program", out / "Formats.ir.json", out=out)
    (out / "host.log").write_text(log, encoding="utf8")
    if "Vulkan errors=0 warnings=0" not in log or "renderer frames=5 programs=1 submissions=5" not in log:
        raise AssertionError(log[-1800:])
    with (out / "host.csv").open() as stream:
        rows = list(csv.DictReader(stream))
    if len(rows) != 5 or any([int(row[k]) for k in ("submissions", "draws", "dispatches", "readback_bytes",
                                                 "copy_bytes")] != [1, 1, 2, 1897, 64] for row in rows):
        raise AssertionError(rows)
    if [int(r["upload_bytes"]) for r in rows] != [411, 0, 0, 0, 0]:
        raise AssertionError("Repeated initialization or padded transfer")
    for name, expected in {
        "mask": bytes(17 * i for i in range(9)), "edges": bytes(255 - i for i in range(18)),
        "motion": struct.pack("<ee", -.25, .5) * 9, "luminance": struct.pack("<e", .125) * 9,
        "distance": struct.pack("<9f", *range(9)),
        "radiance": struct.pack("<I", 960 | (1024 << 11) | (448 << 22)) * 9,
    }.items():
        if (readings / (name + ".bin")).read_bytes() != expected:
            raise AssertionError(("Player output mismatch", name))
    return {p.name: digest(p) for p in readings.glob("*.bin")}


def check(node, admit, exe, dest, player=None):
    out = Path(dest).resolve()
    out.mkdir(exist_ok=True, parents=True)
    os.environ["VK_ADD_LAYER_PATH"] = str(Path(os.environ["VULKAN_SDK"]) / "Bin")
    docs = {}
    command = [node, ROOT / "authoring/build.mjs", "--renderer"]
    for name in ("Formats", "Levels", "Wide", "Packed"):
        plan = out / (name + ".ir.json")
        build = [*command, HERE / (name + ".ts"), "--shaders", HERE / "formats.json", "--out", plan]
        run(*build, out=out)
        run(*build, "--check", out=out)
        run(*command, "--verify", plan, out=out)
        run(admit, "--check", plan, out=out)
        docs[name] = json.loads(plan.read_bytes())
    equal_work(docs["Wide"], docs["Packed"])
    report = dict(plans={k: digest(out / (k + ".ir.json")) for k in docs},
                  executor=digest(Path(exe)), rejected=controls(node, admit, out, docs))
    log = run(exe, "--verify", out, out=out)
    (out / "verification.log").write_text(log, encoding="utf8")
    if "fields=6 compressed=6" not in log or "motion=4147200 exact=1" not in log:
        raise AssertionError(log[-1200:])
    print(log, end="")
    if player:
        report.update(player=digest(Path(player)), outputs=application(player, out))
    (out / "verification.json").write_text(json.dumps(report, indent=2), encoding="utf8")


def equal_work(wide, packed):
    authorized = deepcopy(wide)
    vectors = next(r for r in authorized["resources"] if r["name"] == "vectors")
    if (vectors["width"], vectors["height"], vectors["layers"], vectors["format"]) != (1920, 1080, 2, "rgba16-float"):
        raise AssertionError("Bad reference")
    vectors["format"] = "rg16-float"
    if authorized != packed:
        raise AssertionError("Only motion storage may change")


if __name__ == "__main__":
    check(*sys.argv[1:])
