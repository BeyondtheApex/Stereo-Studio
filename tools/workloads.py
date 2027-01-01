"""Materialize versioned, renderer-ready engine workloads outside the source tree."""
from __future__ import annotations

import argparse
import copy
import hashlib
import json
import os
import re
import shutil
import tempfile
from pathlib import Path

if __package__:
    from .bundle import compute_blocks, compute_modules, module_layout, shader_blob, template_data
else:
    from bundle import compute_blocks, compute_modules, module_layout, shader_blob, template_data

ROOT = Path(__file__).resolve().parents[1]
SPEC = ROOT / "tests/performance/workloads.json"


def read(p: Path):
    return json.loads(p.read_bytes())


def encode(value) -> bytes:
    return json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=False,
                      allow_nan=False).encode("utf-8")


def identity(value) -> str:
    return hashlib.sha256(encode(value)).hexdigest()


def sha(p: Path) -> str:
    h = hashlib.sha256()
    with p.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()


def require(cond, message):
    if not cond:
        raise ValueError(message)


def spec():
    result = read(SPEC)
    require(result["version"] == 1, "unknown workload specification")
    return result


def scale_cast(ir, count: int):
    """Increase independent samplers while sharing the original imported companion asset."""
    cast = ir["cast"]
    roles = cast["roles"]
    require(len(roles) == 1 and 2 <= count <= 64, "cast requires 2..64 actors and one source role")
    base = roles[0]
    moved = {"actor.feet", "actor.rightHand", "actor.rightElbow"}
    targets = {track["target"] for track in base["tracks"]}
    require(moved <= targets, "cast motion binding changed")
    # Fixed camera, spatially offset copies. All advance their own curves and rig.
    for slot in range(1, count - 1):
        role = copy.deepcopy(base)
        role["name"] = f"replica_{slot:02d}"
        dx, dz = .82 * (slot % 4), -.95 * (slot // 4 + 1)
        for track in role["tracks"]:
            if track["target"] in moved:
                for key in track["keys"]:
                    x, y, z = key["value"]
                    key["value"] = [x + dx, y, z + dz]
        roles.append(role)
    return ir


def shader_files(source: Path, ir, case, *, archive=False):
    # The program's digest already locks every referenced compute key.
    # The declared shading bundle is independently versioned and optional.
    files = {}
    for path, expected in compute_modules(ir).items():
        relative = Path(path).relative_to("authoring")
        stage = source.parent / relative
        require(sha(stage)==expected, f"corrupt compute module {relative}")
        files[relative] = stage
    for path, (expected, size) in compute_blocks(ir).items():
        relative = Path(path).relative_to("authoring")
        block = source.parent / relative
        require(block.stat().st_size==size and sha(block)==expected, f"corrupt compute data {relative}")
        files[relative] = block
    if "shader" not in case:
        require("shading" not in ir, "untracked custom module")
        return files
    module = ir["shading"]["module"]
    require(re.fullmatch("[0-9a-f]{64}", module), "malformed module name")
    path = Path(".studio/pipelines") / module
    manifest = path / "manifest.json"
    data = read(source.parent / manifest)
    require(data["module"] == module and case["shader"] == identity(data),
            f"unmatched shader bundle {module}, rebuild or register a new workload revision")
    files[manifest] = source.parent / manifest
    if archive and data.get("version") == 1:
        # Only a frozen, hash-pinned historical measurement can reach this branch.
        # Its old blobs remain auditable without being accepted by the renderer.
        for name, expected in data["hashes"].items():
            require(re.fullmatch("[A-Za-z0-9_-]+", name), "invalid historical shader name")
            item = path / (name + ".spv")
            require(sha(source.parent / item) == expected, f"corrupt archived stage {item}")
            files[item] = source.parent / item
        return files
    templates = path / "templates.json"
    files[templates] = source.parent / templates
    stages, _ = template_data(files[templates].read_bytes(),
                              *module_layout(ir["shading"], files[manifest].read_bytes()))
    for expected in stages.values():
        item = path / shader_blob(expected)
        require(sha(source.parent / item) == expected, f"corrupt stage {item}")
        files[item] = source.parent / item
    return files


def deployed_shaders(root: Path):
    """Fingerprint the entire installed store, including the argument templates."""
    folder = root / "spv"
    files = sorted(p for p in folder.rglob("*") if p.is_file())
    manifest = folder / "templates.json"
    if manifest in files:
        modules = {s["module"] for s in read(manifest)["entries"].values()}
        require(all(re.fullmatch("[0-9a-f]{64}", key) for key in modules), "Invalid shader module")
        require(set(files) == {manifest, *(folder / shader_blob(k) for k in modules)}, "Shader store inventory")
        for key in modules:
            require(sha(folder / shader_blob(key)) == key, "Damaged deployed shader")
    else:
        # Frozen controls from before scene templates remain measurable.
        require(all(p.parent == folder and p.suffix == ".spv" for p in files), "Missing shader templates")
    return files


def selected(case, name, sampling):
    if not sampling:
        return case
    require(name in ("rigid", "mixed"), "sampling needs a physics workload")
    return dict(case, flags=[*case["flags"], "--interpolate-physics"])


def prepare(dest: Path, cases: list[str], casts: list[int] | None = None, *, sampling=False):
    plan = spec()
    require(not dest.exists(), f"expected fresh output directory {dest}")
    require(len(set(cases)) == len(cases) and cases, "select unique workloads")
    casts = casts or []
    require((not casts or "cast" in cases) and len(set(casts)) == len(casts)
            and all(3 <= n <= 64 for n in casts), "scale needs cast and unique counts in [3, 64]")
    manifest = dict(version=plan["version"], settings=plan["settings"], inputs={}, cases={})
    if sampling:
        manifest["sampling"] = True
    assets = {}
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".prepare-", dir=dest.parent) as work:
        temp = Path(work) / "data"
        temp.mkdir()
        for name in cases:
            case = selected(plan["cases"][name], name, sampling)
            source = ROOT / case["source"]
            ir = read(source)
            require(identity(ir) == case["ir"], f"changed IR for {name}, register a new workload revision")
            roles = [ir, *ir.get("cast", {}).get("roles", [])]
            require(ir["views"] == ["left", "right"] and ir.get("samples", 1) == case["samples"]
                    and len(ir["world"]["instances"]) == case["instances"] and len(roles) == case["roles"],
                    f"{name} load definition changed")
            models = {r.get("skeleton", {}).get("asset", "assets/characters/studio.glb") for r in roles}
            models.update(Path(m).with_suffix(".face.json").as_posix() for m in tuple(models)
                          if (ROOT / m).with_suffix(".face.json").is_file())
            require(models == set(case["assets"]) and all(not r.get("skeleton", {}).get("clips") for r in roles),
                    f"unlocked resource for {name}")
            assets.update({Path(model): ROOT / model for model in models})
            assets.update(shader_files(source, ir, case))
            for n in [len(roles), *(casts if name == "cast" else [])]:
                original = n == len(roles)
                key = name if original else f"cast-{n}"
                item = f"{key}.ir.json"
                program = ir if original else scale_cast(copy.deepcopy(ir), n)
                # Preserve original byte stream where possible, including JSON object order.
                raw = (source.read_bytes() if original else
                       json.dumps(program, separators=(",", ":"), ensure_ascii=False, allow_nan=False).encode())
                require(identity(json.loads(raw)) == identity(program), f"unstable source {key}")
                (temp / item).write_bytes(raw)
                manifest["cases"][key] = dict(case, path=item, roles=n, ir=identity(program))
        for dest_path, src in assets.items():
            out = temp / dest_path
            out.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src, out)
            if dest_path.as_posix() in plan["assets"]:
                require(sha(out) == plan["assets"][dest_path.as_posix()], f"changed model {dest_path}")
        for item in sorted(temp.rglob("*")):
            if item.is_file():
                manifest["inputs"][item.relative_to(temp).as_posix()] = sha(item)
        (temp / "workload.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        validate(temp)
        os.rename(temp, dest)
    return manifest


def shader_revision(plan, cases):
    # Archives are validation-only. All scaled and base inputs must come from one build.
    for revision in ({}, *plan.get("archivedShaders", [])):
        if all(item.get("shader") == revision.get(name, plan["cases"][name]).get("shader")
               for key, item in cases.items() for name in [key.split("-")[0]]):
            return revision
    raise ValueError("unknown or mixed workload shader revision")


def validate(folder: Path):
    manifest = read(folder / "workload.json")
    plan = spec()
    require(manifest["version"] == plan["version"] and manifest["settings"] == plan["settings"],
            "different workload revision or quality settings")
    if "sampling" in manifest:
        require(manifest["sampling"] is True, "invalid sampling profile")
    revision = shader_revision(plan, manifest["cases"])
    required = set()
    for key, item in manifest["cases"].items():
        name = key.split("-")[0]
        original = selected(plan["cases"][name], name, manifest.get("sampling"))
        source = ROOT / original["source"]
        ir = read(source)
        require(identity(ir) == original["ir"], f"changed source {name}")
        if name in revision:
            # Only the module reference can differ. Recheck the complete archived IR
            # before deriving scaled cases, then verify the frozen stages as usual.
            pin = revision[name]
            ir["shading"]["module"] = pin["module"]
            require(identity(ir) == pin["ir"], f"changed archived source {name}")
            original = dict(original, ir=pin["ir"], shader=pin["shader"])
        n = original["roles"]
        if key != name:
            require(name == "cast" and re.fullmatch("cast-[0-9]+", key), "unknown derived workload")
            n = int(key[5:])
            require(n > 2 and key == f"cast-{n}", "invalid derived workload")
            ir = scale_cast(ir, n)
        expected = dict(original, path=f"{key}.ir.json", roles=n, ir=identity(ir))
        require(expected == item, f"altered case settings {key}")
        dest = folder / item["path"]
        require(identity(read(dest)) == expected["ir"], f"IR mismatch {key}")
        required.add(item["path"])
        required.update(item["assets"])
        required.update(p.as_posix() for p in shader_files(dest, ir, item, archive=name in revision))
    tracked = set(manifest["inputs"])
    found = {p.relative_to(folder).as_posix() for p in folder.rglob("*") if p.is_file()}
    require(required and required == tracked and found == tracked | {"workload.json"}, "input inventory mismatch")
    for name, expected in manifest["inputs"].items():
        require(sha(folder / name) == expected == plan["assets"].get(name, expected), f"input drift {name}")
    return manifest


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("folder", type=Path)
    p.add_argument("--check", action="store_true")
    names = list(spec()["cases"])
    p.add_argument("--cases", choices=names, nargs="+", default=names)
    p.add_argument("--actors", type=int, nargs="+", help="extra cast sizes (3..64), base cast always has two")
    p.add_argument("--sampling", action="store_true", help="freeze existing rigid/mixed inputs with temporal sampling enabled")
    args = p.parse_args()
    result = validate(args.folder) if args.check else prepare(args.folder, args.cases, args.actors, sampling=args.sampling)
    print(identity(result), *result["cases"])


if __name__ == "__main__":
    main()
