"""Collect a trusted RendererIR or RenderSession without loading modules or invoking a compiler."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import shutil
import stat
import struct
import sys
import tempfile

import bundle
from bundle import check, checked_name, local, read_json, sha

RENDERERS = {"studio-renderer", "studio-render-session"}
PROGRAM = "program.ir.json"
INVENTORY = "renderer-package.json"
FORMAT = "studio-renderer-package"


def document(path, limit):
    check(path.is_file() and 0 < path.stat().st_size <= limit, f"Invalid document: {path.name}")
    data = read_json(path.read_bytes())
    bundle.check_portable(data)
    return data


def token(value, size=64):
    return isinstance(value, str) and 0 < len(value) <= size and re.fullmatch(r"[A-Za-z0-9_.-]+", value)


def version(value, maximum=0xffffffff):
    return type(value) in (int, float) and 1 <= value <= maximum and int(value) == value


COMMON = {"format", "version", "platform", "architecture", "implementation", "library", "dependencies"}
PASS_FIELDS = {"name", "abi", "entry", "contract", "configVersion", "views", "requires", "failure"}


def declaration(meta, named):
    entries = ("studioRenderPassByName", "studioSubmitPassByName") if named else ("studioRenderPass", "studioSubmitPass")
    check(version(meta["abi"], 1) and meta["entry"] in entries, "Incompatible render pass entry or ABI")
    check(meta["failure"] == "reject" and token(meta["name"]) and version(meta["contract"]) and
          version(meta["configVersion"]), "Invalid render pass declaration")
    views = meta["views"]
    check(isinstance(views, dict) and set(views) == {"mode", "maxBatch", "history"} and
          views["mode"] in ("independent", "single", "batch") and type(views["history"]) is bool and
          version(views["maxBatch"], 32 if views["mode"] == "batch" else 1), "Invalid render pass views")
    required = meta["requires"]
    check(isinstance(required, list) and len(required) <= 64 and all(token(v, 255) for v in required)
          and len(set(required)) == len(required), "Invalid render pass requirements")
    if meta["entry"] == entries[1]:
        pairs = ({"D3D12_RESOURCE", "D3D12_FENCE"}, {"OPAQUE_WIN32_MEMORY", "OPAQUE_WIN32_TIMELINE"})
        check((set(required) & (pairs[0] | pairs[1])) in pairs,
              "Missing external memory or fence declaration, or mixed transports")


def catalog(meta):
    """Keep packaging independent of the SDK, Node and the machine that will load the DLLs."""
    check(isinstance(meta, dict) and version(meta.get("version"), 2), "Invalid render pass manifest")
    named = meta["version"] == 2
    check(set(meta) == COMMON | ({"passes"} if named else PASS_FIELDS) and meta["format"] == "studio-render-pass" and
          meta["platform"] == "windows" and meta["architecture"] == "x64" and token(meta["implementation"]),
          "Invalid render pass manifest")
    passes = meta["passes"] if named else [meta]
    check(isinstance(passes, list) and passes, "Expected a nonempty render pass list")
    by_name = {}
    for item in passes:
        if named:
            check(isinstance(item, dict) and set(item) == PASS_FIELDS, "Invalid pass fields")
        declaration(item, named)
        check(item["name"] not in by_name, f"Duplicate render pass {item['name']}")
        by_name[item["name"]] = item
    check(isinstance(meta["dependencies"], list) and len(meta["dependencies"]) <= 64, "Invalid dependencies")
    names = set()
    for i, binary in enumerate((meta["library"], *meta["dependencies"])):
        check(isinstance(binary, dict), "Expected DLL record")
        fields = {"file", "sha256"}
        if i and "external" in binary:
            fields.add("external")
            check(isinstance(binary["external"], str) and re.fullmatch("[A-Z][A-Z0-9_]{0,63}", binary["external"]),
                  "Invalid external directory variable")
        check(set(binary) == fields and token(binary["file"], 128) and len(binary["file"]) > 4 and
              checked_name(binary["file"]).endswith(".dll") and isinstance(binary["sha256"], str) and
              bundle.HEX64.fullmatch(binary["sha256"]), "Expected an exact DLL name and digest")
        name = binary["file"].lower()
        check(name not in names, f"Duplicate render pass DLL {name}")
        names.add(name)
    return by_name


def select(by_name, name, contract, config):
    check(token(name) and name in by_name, f"Unknown render pass {name}")
    item = by_name[name]
    check(version(contract) and item["contract"] == contract, "Incompatible render pass port contract")
    check(version(config) and item["configVersion"] == config, "Incompatible render pass configuration version")
    return item


def validate(meta, contract, config, name=None):
    by_name = catalog(meta)
    return {**meta, **select(by_name, meta.get("name") if name is None else name, contract, config)}


def manifest_path(name):
    check(isinstance(name, str) and checked_name(name).endswith(".json") and len(name.encode()) <= 1024
          and all(len(p.encode()) <= 255 for p in name.split("/")), "Invalid render pass manifest path")
    return name


def selected(ir):
    check(ir["format"] in RENDERERS and ir.get("version") == 2, "Unsupported renderer program version or format")
    units = ir["pipelines"] if ir["format"] == "studio-render-session" else [dict(name="main", graph=ir)]
    for unit in units:
        graph = unit["graph"]
        check(graph.get("format") == "studio-renderer" and graph.get("version") == 2,
              "Unsupported renderer graph version or format")
        for step in graph["steps"]:
            if step["op"] == "external":
                yield f"{unit['name']}/{step['name']}", step["extension"]


def imports(file, declared):
    try:
        deps = bundle.imports(file)
        with file.open("rb") as data:
            data.seek(60)
            nt = int.from_bytes(data.read(4), "little")
            data.seek(nt+22)
            check(int.from_bytes(data.read(2), "little") & 0x2000, f"Expected a DLL: {file.name}")
    except (IndexError, struct.error, UnicodeError) as e:
        raise ValueError(f"Invalid DLL: {file.name}") from e
    for dep in deps:
        check(dep in declared or dep.startswith("api-ms-win-") or bundle.CRT.fullmatch(dep)
              or dep in {"vulkan-1.dll", "d3d12.dll", "dxgi.dll"} or dep[:-4] in bundle.SYSTEM,
              f"Undeclared DLL {file.name} -> {dep}")
    return deps


def passes(ir, parent, sink=None, prefix=""):
    """With a sink, copy bytes before checking them. Without it, re-read the published package."""
    manifests, records, copied = {}, {}, {}
    implementations, helpers = set(), {}

    def include(name, source):
        if name not in copied:
            copied[name] = sink.add(prefix+name, source) if sink else source
        return copied[name]

    for site, spec in selected(ir):
        try:
            name = manifest_path(spec["manifest"])
            if name not in manifests:
                source = local(parent, name).resolve(strict=True)
                file = include(name, source)
                meta = document(file, 65536)
                manifests[name] = catalog(meta)
                main = meta["library"]["file"].lower()
                implementations.add(main)
                declared = {item["file"].lower() for item in meta["dependencies"]}
                binaries = {}
                total = 0
                for binary in (meta["library"], *meta["dependencies"]):
                    dll = binary["file"]
                    if dll.lower() != main:
                        key = dll.lower()
                        binding = binary["sha256"], binary.get("external")
                        prior = helpers.setdefault(key, binding)
                        check(prior == binding, f"Versioned dependency name required: {dll}")
                    if "external" in binary:
                        binaries[dll] = dict(external=binary["external"], sha256=binary["sha256"])
                        continue
                    member = (Path(name).parent/dll).as_posix()
                    target = include(member, local(source.parent, dll))
                    total += target.stat().st_size
                    check(target.stat().st_size <= 256 << 20 and total <= 1 << 30, "Oversized render pass DLLs")
                    check(sha(target) == binary["sha256"], f"Render pass digest mismatch: {dll}")
                    binaries[dll] = dict(file=prefix+member, sha256=binary["sha256"], imports=imports(target, declared))
                records[name] = dict(implementation=meta["implementation"], sha256=sha(file), binaries=binaries)
                if meta["version"] == 1:
                    records[name]["name"] = meta["name"]
                else:
                    records[name]["names"] = set()
            item = select(manifests[name], spec["name"], spec["contract"], spec["configVersion"])
            submitted = item["entry"] in ("studioSubmitPass", "studioSubmitPassByName")
            check(spec.get("execution", "host") == ("external" if submitted else "host"), "Mismatched execution mode")
            check(spec["views"] == item["views"] and type(spec["views"]["history"]) is bool and
                  version(spec["views"]["maxBatch"]), "Incompatible render pass reference")
            if "names" in records[name]:
                records[name]["names"].add(item["name"])
        except (KeyError, TypeError, ValueError, OSError) as e:
            raise ValueError(f"Render pass {site}: {e}") from e
    check(not implementations.intersection(helpers), "Render pass dependency collides with an implementation")
    for record in records.values():
        if "names" in record:
            record["names"] = sorted(record["names"])
    return records


def libraries(records):
    return {ref["file"] for module in records.values() for ref in module["binaries"].values() if "file" in ref}


def shaders(ir, parent, sink=None, prefix=""):
    keys = set()

    def visit(value):
        if isinstance(value, list):
            for item in value:
                visit(item)
        if isinstance(value, dict):
            if "module" in value:
                key = value["module"]
                check(isinstance(key, str) and bundle.HEX64.fullmatch(key), "Invalid renderer module key")
                keys.add(key)
            for item in value.values():
                visit(item)
    visit(ir)
    for key in sorted(keys):
        name = bundle.shader_blob(key)
        source = local(parent, name)
        target = sink.add(prefix+name, source) if sink else source
        check(sha(target) == key, f"Renderer module digest mismatch: {key}")
        with target.open("rb") as stream:
            bundle.check_spirv(stream, target.stat().st_size, name)
    return sorted(keys)


def verify(root):
    info = document(local(root, INVENTORY), bundle.MAX_MANIFEST)
    check(info["format"] == FORMAT and version(info["version"], 1) and info["program"] == PROGRAM,
          "Invalid renderer package")
    files = info["files"]
    check(len(files) <= bundle.MAX_FILES and len({n.casefold() for n in files}) == len(files),
          "Invalid or ambiguous renderer inventory")
    actual = set()
    for path in root.rglob("*"):
        flags = getattr(path.lstat(), "st_file_attributes", 0)
        check(not path.is_symlink() and not flags & stat.FILE_ATTRIBUTE_REPARSE_POINT, "Linked package member")
        if not path.is_dir():
            check(path.is_file(), "Unexpected package member")
            actual.add(path.relative_to(root).as_posix())
    check(actual == set(files) | {INVENTORY}, "Unexpected or missing renderer package files")
    for name, row in files.items():
        file = local(root, name)
        check(0 < row["bytes"] <= bundle.MAX_FILE and file.stat().st_size == row["bytes"] and
              row["sha256"] == sha(file), f"Renderer package digest mismatch: {name}")
    ir = document(root/PROGRAM, 128 << 20)
    selected_passes = passes(ir, root)
    check(info["passes"] == selected_passes, "Stale render pass package records")
    notices = info["notices"]
    check(all(Path(checked_name(n)).parent == Path("licenses") and n.endswith(".txt") for n in notices),
          "Bad notice path")
    expected = {PROGRAM, *selected_passes, *libraries(selected_passes), *notices}
    expected.update(bundle.shader_blob(key) for key in shaders(ir, root))
    check(expected == set(files), "Unselected or missing renderer assets")
    return info


def freeze(program, dest, notices=()):
    check(not dest.exists(), "Renderer package destination already exists")
    program = program.resolve(strict=True)
    dest.parent.mkdir(parents=True, exist_ok=True)
    stage = Path(tempfile.mkdtemp(prefix="renderer-package-", dir=dest.parent))
    try:
        sink = bundle.Sink(stage)
        ir = document(sink.add(PROGRAM, program), 128 << 20)
        records = passes(ir, program.parent, sink)
        shaders(ir, program.parent, sink)
        credits = []
        for source in notices:
            name = "licenses/"+source.stem+".txt"
            sink.add(name, source)
            credits.append(name)
        info = dict(format=FORMAT, version=1, program=PROGRAM, passes=records, notices=credits, files=sink.files)
        (stage/INVENTORY).write_text(json.dumps(info, sort_keys=True, indent=2)+"\n", encoding="utf8")
        checked = verify(stage)
        stage.rename(dest)
        return checked
    finally:
        if stage.is_dir():
            shutil.rmtree(stage)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("--notice", action="append", type=Path, default=[])
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--out", type=Path)
    action.add_argument("--verify", action="store_true")
    args = parser.parse_args()
    info = verify(args.source) if args.verify else freeze(args.source, args.out, args.notice)
    print(f"Verified {len(info['files'])} files, {len(info['passes'])} render pass packages, {PROGRAM}")


if __name__ == "__main__":
    try:
        main()
    except (KeyError, TypeError, ValueError, OSError) as error:
        sys.exit(f"Cannot prepare renderer package: {error}")
