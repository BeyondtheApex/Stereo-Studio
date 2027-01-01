"""Exercise real alpha-tested character shadows before and after actor replacement."""
import argparse
from copy import deepcopy
import json
from pathlib import Path
import shutil
import struct
import tempfile
import zlib

from check_deferred import require, run


def texture(sides):
    def chunk(name, data):
        return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data))

    header = struct.pack(">IIBBBBB", 8, 8, 8, 6, 0, 0, 0)
    row = b"\0" + b"".join(bytes((255, 255, 255, a)) * 4 for a in sides)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
            chunk(b"IDAT", zlib.compress(row * 8)) + chunk(b"IEND", b""))


def variants(source, dest):
    glb = source.read_bytes()
    length, tag = struct.unpack_from("<I4s", glb, 12)
    require(tag == b"JSON", "Missing studio actor")
    doc = json.loads(glb[20:20 + length])
    payload = glb[28 + length:]
    require(len(doc["buffers"]) == 1 and len(doc["materials"]) == 1, "Unexpected studio actor")
    doc["buffers"][0]["uri"] = "common.bin"
    (dest / "common.bin").write_bytes(payload)
    empty = bytearray(payload)
    for mesh in doc["meshes"]:
        for part in mesh["primitives"]:
            accessor = doc["accessors"][part["indices"]]
            view = doc["bufferViews"][accessor["bufferView"]]
            size = {5123: 2, 5125: 4}[accessor["componentType"]]
            require(view.get("byteStride", size) == size, "Interleaved indices")
            offset = view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
            count = accessor["count"] * size
            empty[offset:offset + count] = bytes(count)
    (dest / "empty.bin").write_bytes(empty)
    for image, sides in (("white", (255, 255)), ("clear", (0, 0)), ("half", (0, 255))):
        (dest / f"{image}.png").write_bytes(texture(sides))
    # Identical RGB and a real sampler in every case. Equality belongs to
    # the fully visible side of both Mask and the stage's Blend approximation.
    for name, mode, alpha, image in (
        ("opaque", "OPAQUE", 0, "white"), ("empty", "OPAQUE", 0, "white"),
        ("mask", "MASK", .499, "white"), ("edge", "MASK", .5, "white"),
        ("blend", "BLEND", .339, "white"), ("blendEdge", "BLEND", .34, "white"),
        ("transparent", "MASK", 1, "clear"), ("pattern", "MASK", 1, "half"),
    ):
        variant = deepcopy(doc)
        material = variant["materials"][0]
        material.update(alphaMode=mode, alphaCutoff=.5)
        pbr = material["pbrMetallicRoughness"]
        pbr["baseColorFactor"] = [1, 1, 1, alpha]
        tex = variant["textures"][pbr["baseColorTexture"]["index"]]
        variant["images"][tex["source"]] = {"uri": f"{image}.png"}
        if name == "empty":
            variant["buffers"][0]["uri"] = "empty.bin"
        (dest / f"{name}.gltf").write_text(json.dumps(variant), encoding="utf8")


def native_templates(stock, dest, aliases):
    # A custom shading project obtains these two entries from the deployed
    # native package even when its own shader library contains neither.
    manifest = json.loads((stock / "templates.json").read_bytes())
    for field in ("entries", "streams"):
        manifest[field] = {k: v for k, v in manifest[field].items() if k in aliases}
    data = Path(".studio/renderer")
    (dest / data).mkdir(parents=True)
    for entry in manifest["entries"].values():
        shutil.copyfile(stock / data / (entry["module"] + ".spv"), dest / data / (entry["module"] + ".spv"))
    (dest / "templates.json").write_text(json.dumps(manifest), encoding="utf8")


def check(native, cases, out):
    variants(native.parent / "assets/characters/studio.glb", out)
    native_templates(native.parent / "spv", out / "native", {"shadowCutoutVertex"})
    native_templates(native.parent / "spv", out / "ready", {"shadowCutoutVertex", "shadowCutoutDepth"})
    log = run([native, native.parent, cases, out, "--cutout"], out / "cutout.log")
    summary = "cutout_cases=6 references=2 rejected=1 replays=8 bytes=460800"
    require(summary in log, log[-1500:])
    print(summary)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native", type=Path, required=True)
    parser.add_argument("--cases", type=Path, required=True)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    paths = args.native.resolve(), args.cases.resolve()
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
        check(*paths, args.output.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="studio-cutout-") as folder:
            check(*paths, Path(folder))
