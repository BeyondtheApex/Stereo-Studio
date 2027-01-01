"""Compare shipped SPIR-V and a filter-prefix build with the emitted Vulkan layout.

Use the SDK's independent reflection and validation tools, including the actual
array wrappers produced by Slang. No Vulkan device, JS or npm is required.
"""
from __future__ import annotations
import argparse
from copy import deepcopy
import json
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
PLAN = json.loads((ROOT / "contracts/generated/gpu.json").read_bytes())["types"]


class Mismatch(ValueError):
    pass


def require(ok, why):
    if not ok:
        raise Mismatch(why)


def fields(name):
    info = PLAN[name]
    if "base" in info:
        yield from fields(info["base"])
    yield from info["fields"]


def element(reflection, actual, label):
    # A Slang constant array may be a named struct with a single data member.
    if "array" in actual:
        return actual
    wrapper = reflection.get(actual["type"], {}).get("members", [])
    require(len(wrapper) == 1 and wrapper[0].get("offset") == 0, label+" array wrapper")
    return wrapper[0]


def check_struct(reflection, actual_id, expected, seen):
    if (actual_id, expected) in seen:
        return
    members = reflection.get(actual_id, {}).get("members", [])
    expected_fields = list(fields(expected))
    require(len(members) == len(expected_fields), expected+" member count")
    for item, spec in zip(members, expected_fields, strict=True):
        name = expected+"."+spec["name"]
        require(item["name"] == spec["name"], name+" member order")
        require(item.get("offset") == spec["offset"], name+" offset")
        if "count" in spec:
            item = element(reflection, item, name)
            require(item.get("array") == [spec["count"]] and
                    item.get("array_size_is_literal") == [True], name+" array length")
            require(item.get("array_stride") == spec["stride"], name+" array stride")
        else:
            require("array" not in item, name+" unexpected array")
        if spec["type"] in PLAN:
            check_struct(reflection, item["type"], spec["type"], seen)
        else:
            require(item["type"] == spec["spv"], name+" scalar width or shape")
            if spec["spv"] == "mat4":
                # Slang transposes matrix types on this SPIR-V target. Match
                # the pre-migration decoration for -matrix-layout-column-major.
                require(item.get("matrix_stride") == 16 and item.get("row_major") is True,
                        name+" matrix stride or orientation")
    seen.add((actual_id, expected))


def uniform(document, expected):
    choices = [v for v in document.get("ubos", []) if v.get("set") == 0 and v.get("binding") == 0]
    require(len(choices) == 1, expected+" set 0 binding 0")
    block = choices[0]
    require(block.get("block_size") == PLAN[expected]["bytes"], expected+" block size")
    seen = set()
    check_struct(document["types"], block["type"], expected, seen)
    require(any(name == "PointLamp" for _, name in seen), expected+" lights missing")
    return block["type"]


def negative(document, expected, name, attribute, bad):
    changed = deepcopy(document)
    actual = changed["types"]
    record = actual[uniform(changed, expected)]
    member = next(item for item in record["members"] if item["name"] == name)
    if attribute != "offset":
        # Multiple matrices can reference the very same SPIR-V type. Keep
        # this injected fault local so a different member cannot trip first.
        if "array" not in member:
            actual["_fault"] = deepcopy(actual[member["type"]])
            member["type"] = "_fault"
        member = element(actual, member, name)
    member[attribute] = bad
    try:
        uniform(changed, expected)
    except Mismatch as exc:
        require(name in str(exc), "unexpected failure for "+name)
        return
    raise Mismatch("accepted reflected "+name+" with bad "+attribute)


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--spv", type=Path, required=True, help="built player SPIR-V directory")
    cli.add_argument("--cross", default="spirv-cross")
    cli.add_argument("--slangc", default="slangc")
    cli.add_argument("--val", default="spirv-val")
    args = cli.parse_args()

    def run(*argv):
        return subprocess.check_output(argv, timeout=40)

    def reflect(path):
        run(args.val, "--target-env", "vulkan1.4", path)
        return json.loads(run(args.cross, path, "--reflect"))

    templates = json.loads((args.spv / "templates.json").read_bytes())
    shaders = templates["entries"]
    builtin = json.loads((ROOT / "shaders/entries.json").read_bytes())
    native = json.loads((ROOT / "shaders/native.json").read_bytes())
    require(set(shaders) == set(builtin) | set(native), "shipped entry mismatch")
    store = args.spv / ".studio/renderer"
    require(not list(args.spv.glob("*.spv")), "unexpected flat shader output")
    require({file.name for file in store.iterdir()} == {s["module"]+".spv" for s in shaders.values()},
            "orphan or missing shader module")
    programs = {}
    for alias, source in {**builtin, **native}.items():
        entry = shaders[alias]
        doc = reflect(store / (entry["module"]+".spv"))
        require(doc["entryPoints"][0]["name"] == source["entry"], alias+" entry mismatch")
        arguments = [v for key in ("ubos", "ssbos", "separate_images", "separate_samplers", "images")
                     for v in doc.get(key, [])]
        require(all(a["set"] == 0 for a in arguments), alias+" nonzero descriptor set")
        require({a["binding"] for a in arguments} == {a["binding"] for a in entry["args"]},
                alias+" retained binding mismatch")
        if entry["stage"] == "vertex":
            layout = templates["streams"].get(alias, {})
            locations = {a["location"] for a in layout.get("attributes", [])}
            require(locations == {a["location"] for a in doc.get("inputs", [])}, alias+" vertex layout")
            if locations:
                vertex = PLAN["SurfaceVertex"]
                require(layout["stride"] == vertex["bytes"] and all(
                    a["offset"] == vertex["fields"][a["location"]]["offset"] for a in layout["attributes"]),
                    alias+" SurfaceVertex projection")
        programs[alias] = doc
    skin, surface = programs["skin"], programs["surfacePixel"]
    uniform(skin, "SceneData")
    uniform(surface, "ExtendedScene")
    with tempfile.TemporaryDirectory(prefix="studio-layout-") as tmp:
        # The filter variant is emitted by the authoring compiler and not
        # always present in the player's built-in SPIR-V directory.
        path = Path(tmp)/"filter.spv"
        test = ROOT/"tests/contracts/FilterLayout.slang"
        run(args.slangc, test, "-I", ROOT/"shaders", "-entry", "verifyLayout",
            "-profile", "spirv_1_5", "-target", "spirv", "-matrix-layout-column-major", "-o", path)
        uniform(reflect(path), "FilterScene")

    push = surface.get("push_constants", [])
    require(len(push) == 1, "surface push constants")
    check_struct(surface["types"], push[0]["type"], "Params", set())
    vertices = [k for k, v in skin["types"].items() if v.get("name", "").split("_")[0] == "SurfaceVertex"]
    require(len(vertices) == 1, "skin storage vertex")
    check_struct(skin["types"], vertices[0], "SurfaceVertex", set())
    buffers = [member for v in skin["types"].values() for member in v.get("members", [])
               if member["type"] == vertices[0] and "array" in member]
    require(buffers and all(b.get("array_stride") == PLAN["SurfaceVertex"]["bytes"] for b in buffers),
            "skin vertex storage stride")

    negative(skin, "SceneData", "keyRGB", "offset", -1)
    negative(skin, "SceneData", "eyeVP", "matrix_stride", 8)
    negative(surface, "ExtendedScene", "inverseVP", "row_major", False)
    negative(surface, "ExtendedScene", "lamps", "array", [123])
    negative(surface, "ExtendedScene", "lamps", "array_stride", 16)
    negative(surface, "ExtendedScene", "operations", "type", "vec4")
    print("SPIR-V fields, offsets, strides, major order, push constants and six fault injections passed")


if __name__ == "__main__":
    main()
