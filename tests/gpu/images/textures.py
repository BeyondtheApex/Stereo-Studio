"""Verify public shape and sampler contracts on cold admission and real GPU execution."""
from copy import deepcopy
import json
import os
from pathlib import Path
import struct
import sys

from formats import HERE, ROOT, digest, run


def rejected(command, admit, out, original):
    errors = {}
    broken = out / "bad.ir.json"

    def check(label, update):
        doc = deepcopy(original)
        resources = {r["name"]: r for r in doc["resources"]}
        args = {a["name"]: a for a in doc["steps"][1]["kernel"]["args"]}
        update(doc, resources, args)
        broken.write_text(json.dumps(doc), encoding="utf8")
        errors[label] = [run(*command, "--verify", broken, out=out, reject=True),
                         run(admit, "--check", broken, out=out, reject=True)]
        broken.unlink()

    check("volume layers", lambda d, r, a: r["volume"].update(layers=2))
    check("volume cube", lambda d, r, a: r["volume"].update(cube=True))
    check("volume msaa", lambda d, r, a: r["volume"].update(samples=4, mips=1))
    check("flat volume", lambda d, r, a: r["volume"].pop("depth"))
    check("depth zero", lambda d, r, a: r["volume"].update(depth=0))
    check("rectangular cube", lambda d, r, a: r["probes"].update(width=5))
    check("incomplete cube", lambda d, r, a: r["probes"].update(layers=13))
    check("plain array", lambda d, r, a: r["probes"].pop("cube"))
    check("cube origin", lambda d, r, a: a["sky"]["view"].update(first=1))
    check("cube size", lambda d, r, a: a["sky"]["view"].update(count=5))
    check("cube array size", lambda d, r, a: a["probes"]["view"].update(count=11))
    check("multiface 2d", lambda d, r, a: a["face"]["view"].update(count=2))
    check("level end", lambda d, r, a: a["sky"]["view"].update(levels=3))
    check("empty levels", lambda d, r, a: a["sky"]["view"].update(levels=0))
    check("unwritten level", lambda d, r, a: a["stamped"]["view"].update(levels=2))
    check("unwritten layer", lambda d, r, a: a["stamped"]["view"].update(mip=0))
    check("storage levels", lambda d, r, a: d["steps"][0]["kernel"]["args"][0]["view"].update(levels=1))
    check("output levels", lambda d, r, a: d["outputs"][1]["view"].update(levels=1))
    check("lod range", lambda d, r, a: a["lod"]["sampling"].update(maxLod=0))
    check("negative lod", lambda d, r, a: a["lod"]["sampling"].update(minLod=-1))
    check("anisotropy", lambda d, r, a: a["lod"]["sampling"].update(anisotropy=0))
    check("unknown mode", lambda d, r, a: a["lod"]["sampling"].update(w="fold"))
    check("sample plus preset", lambda d, r, a: a["lod"].update(sampler="linear-clamp"))
    check("descriptor on image", lambda d, r, a: a["volume"].update(sampling={}))
    check("missing compare", lambda d, r, a: a["compareDepth"]["sampling"].pop("compare"))
    check("wrong compare", lambda d, r, a: a["edge"]["sampling"].update(compare="greater"))
    check("non-depth", lambda d, r, a: r["shadow"].update(semantic="data", format="r32-float"))
    return errors


def application(node, player, out, program):
    def write(label, data):
        (out / (label + ".pixels")).write_bytes(struct.pack(f"<{len(data)}f", *data))

    write("probes", [20 * mip + layer + 1 for mip in range(3) for layer in range(12)
                     for _ in range((4 >> mip)**2)])
    write("volume", [10 * mip + z + 1 for mip in range(3) for z in range(4 >> mip)
                     for _ in range((4 >> mip)**2)])
    binding = out / "host.bindings.json"
    run(node, ROOT / "authoring/build.mjs", "--bindings", HERE / "ImageBindings.ts",
        "--out", binding, out=out)
    readings = out / "output"
    cmd = [player, "--program", program, "--bindings", binding, "--headless", "--validate",
           "--profile", "--frames", "5", "--fps", "90", "--readback", readings]
    log = run(*cmd, out=out)
    (out / "host.log").write_text(log, encoding="utf8")
    expected = [v for i in range(6) for v in (27+i, 21+i, 47+i, 47+i)]
    expected += [29, 25, 2, 11, 4, 3, 1, 0, 0, 2, 0, 39]
    if ((readings / "samples.bin").read_bytes() != struct.pack("<36f", *expected) or
            (readings / "shape.bin").read_bytes() != struct.pack("<8f", *range(8))):
        raise AssertionError("Wrong volume, face or sampler readback")
    if ("Vulkan errors=0 warnings=0" not in log or "renderer frames=5 programs=1 submissions=5" not in log or
            not all(token in log.split() for token in ("image_ports=2", "image_source_bytes=1300",
                "image_publications=2", "image_hits=8", "image_submissions=1", "image_uploaded_bytes=1300"))):
        raise AssertionError(log[-1500:])
    source = out / "volume.pixels"
    complete = source.read_bytes()
    try:
        source.write_bytes(complete[:-4])
        if "Wrong packed texture size" not in run(*cmd, out=out, reject=True):
            raise AssertionError("Expected volume byte-count diagnostic")
    finally:
        source.write_bytes(complete)
    return {p.name: digest(p) for p in readings.glob("*.bin")}


def check(node, admit, exe, dest, player=None):
    out = Path(dest).resolve()
    out.mkdir(exist_ok=True, parents=True)
    os.environ["VK_ADD_LAYER_PATH"] = str(Path(os.environ["VULKAN_SDK"]) / "Bin")
    command = [node, ROOT / "authoring/build.mjs", "--renderer"]
    plan = out / "Textures.ir.json"
    build = [*command, HERE / "Textures.ts", "--shaders", HERE / "textures.json", "--out", plan]
    run(*build, out=out)
    run(*build, "--check", out=out)
    run(*command, "--verify", plan, out=out)
    run(admit, "--check", plan, out=out)
    errors = rejected(command, admit, out, json.loads(plan.read_bytes()))
    report = dict(plan=digest(plan), executor=digest(Path(exe)), rejected=errors)
    log = run(exe, plan, out=out)
    (out / "verification.log").write_text(log, encoding="utf8")
    if "cube=12 mips=3 volume=292 subviews=2 samples=36 samplers=4 hits=4" not in log:
        raise AssertionError(log[-1000:])
    print(log, end="")
    if player:
        report.update(player=digest(Path(player)), outputs=application(node, player, out, plan))
    (out / "verification.json").write_text(json.dumps(report, indent=2), encoding="utf8")


if __name__ == "__main__":
    check(*sys.argv[1:])
