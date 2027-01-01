"""Freeze a trusted, prepared launch into a relocatable native host folder.

Only packaging requires Python, the source tree and dependency notices.
This tool copies and checks files without loading project DLLs.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import stat
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import bundle
import renderer_packages
from bundle import check, checked_name, local, read_json, sha

ENTRY = "studio_host.exe"
RECEIPT = "launch.json"
INVENTORY = "launch-bundle.json"
FORMAT = "studio-launch-bundle"
RENDERERS = renderer_packages.RENDERERS
TAPE = "authoring/commands.json"
TAPE_LIMIT = 32 << 20
TAPE_DIGEST = "commandReplaySha256"


def relative(name):
    return checked_name(name.replace("\\", "/"))


def document(path, limit):
    check(path.is_file() and 0 < path.stat().st_size <= limit, f"Invalid document {path.name}")
    return read_json(path.read_bytes())


def write_json(data):
    bundle.check_portable(data)
    return json.dumps(data, ensure_ascii=False, allow_nan=False, indent=2, sort_keys=True) + "\n"


def gather_renderer(sink, ir, parent):
    """Preserve the IR-relative location of all selected public shader modules."""
    return renderer_packages.shaders(ir, parent, sink, "authoring/")


def selected_input(request, flag):
    options = request["options"].get(flag, {})
    check(isinstance(options, dict) and set(options) <= {"project", "cli"}, f"Invalid source for {flag}")
    if "project" in options:
        check(isinstance(options["project"], str), f"Expected project path for {flag}")
        relative(Path(options["project"]).as_posix())
    origin = "cli" if "cli" in options else "project"
    value = options.get(origin, False)
    check(value is False or isinstance(value, str) and value, f"Expected path for {flag}")
    if flag == "--command-replay" and value is False:
        check(TAPE_DIGEST not in request, "Unused command tape digest")
    return options, origin, value


def file_input(origin, value, project, receipt, *, directory=False):
    if origin == "cli" and Path(value).is_absolute():
        # Explicit CLI inputs are resolved by launch.mjs against the caller.
        source = Path(value)
        check(source.resolve(strict=True) == source, "Expected canonical CLI input")
        path = local(source.parent, relative(source.name))
    else:
        path = local(project if origin == "project" else receipt.parent, relative(Path(value).as_posix()))
    check(path.is_dir() if directory else path.is_file(), f"Missing launch input {path}")
    return path


def scene_inputs(request, receipt, project, scene):
    avatar = builtins = None
    for flag in ("--avatar", "--spv"):
        options, origin, value = selected_input(request, flag)
        if value is False:
            continue
        check(scene, f"Expected a scene for {flag}")
        path = file_input(origin, value, project, receipt, directory=flag == "--spv")
        if flag == "--avatar":
            name = "overrides/avatar/" + relative(path.name)
            avatar = name, path
            options[origin] = "authoring/" + name
        else:
            builtins = path
            options[origin] = "spv"
    return avatar, builtins


def check_scene_inputs(request, folder, files, program_format):
    _, _, avatar = selected_input(request, "--avatar")
    _, _, builtins = selected_input(request, "--spv")
    if avatar or builtins:
        check(program_format == "stereo-studio", "Unexpected scene overrides")
    if avatar:
        check(avatar in files and avatar.endswith((".gltf", ".glb")), "Missing frozen avatar")
        source = local(folder, avatar)
        for uri in bundle.local_resources(source):
            check(local(source.parent, uri).is_file(), f"Missing avatar resource {uri}")
    if builtins:
        check(builtins == "spv" and "spv/templates.json" in files, "Missing frozen shader library")
    if program_format not in RENDERERS:
        sizes = {name: row["bytes"] for name, row in files.items()}
        check(sizes[bundle.PROGRAM] < 32 << 20, "Program exceeds 32 MiB")
        ir = bundle.program(local(folder, bundle.PROGRAM).read_bytes())
        check(ir["format"] == program_format, "Unexpected launch program type")
        bundle.verify_program_files(ir, files, sizes, lambda name: local(folder, name).open("rb"))


def gather_replay(sink, request, receipt, project):
    options, origin, value = selected_input(request, "--command-replay")
    if value is False:
        return
    # Legacy relative options were opened after chdir to the prepared folder.
    pinned = TAPE_DIGEST in request
    check(not pinned or origin != "cli" or Path(value).is_absolute(), "Expected absolute CLI command tape path")
    path = file_input(origin, value, project if pinned else receipt.parent, receipt)
    check(path.is_file() and 0 < path.stat().st_size <= TAPE_LIMIT, "Invalid command tape input")
    sink.add(TAPE, path)
    digest = sink.files[TAPE]["sha256"]
    check(not pinned or request[TAPE_DIGEST] == digest, "Command tape digest mismatch")
    options[origin] = TAPE
    request[TAPE_DIGEST] = digest


def gather_bindings(sink, request, receipt, project):
    """Bind project and CLI file references relative to their original owners."""
    options, origin, value = selected_input(request, "--bindings")
    if value is False:
        return False, []
    path = file_input(origin, value, project, receipt)
    spec = document(sink.add("authoring/host.bindings.json", path), 64 << 20)
    check(spec.get("format") == "studio-renderer-bindings" and spec.get("version") == 1,
          "Unexpected renderer bindings")
    bundle.check_portable(spec)
    if "runtime" in spec:
        name = relative(spec["runtime"]["program"])
        runtime = document(sink.add("authoring/" + name, local(path.parent, name)), 64 << 20)
        check(runtime.get("format") == "studio-runtime" and runtime.get("version") == 1,
              "Unexpected Runtime IR")
        bundle.check_portable(runtime)
    images = set()
    for image in spec.get("images", []):
        for sample in image["samples"]:
            name = relative(sample["file"])
            if name not in images:
                sink.add("authoring/" + name, local(path.parent, name))
                images.add(name)
    actors = [a for cast in spec.get("casts", []) for a in cast["actors"] if "skeleton" in a and "instanceOf" not in a]
    if actors:
        world = dict(skeleton=actors[0]["skeleton"], cast=dict(roles=actors[1:]))
        bundle.gather_assets(sink, world, [path.parent])
    options[origin] = "authoring/host.bindings.json"
    return "physics" in spec, [a["skeleton"].get("asset", "assets/characters/studio.glb") for a in actors]


def stage(receipt, folder, binary, work, sdk, crt=None, notices=()):
    request = document(receipt, 1 << 20)
    project = Path(request["project"])
    check(project.is_absolute() and project.is_dir(), "Expected prepared project root")
    sink = bundle.Sink(folder)
    modules = []
    originals = set()

    def source(ref):
        path = local(project, relative(ref["file"]))
        meta = path.stat()
        identity = meta.st_dev, meta.st_ino
        check(identity not in originals, "Duplicate launch module or input")
        originals.add(identity)
        return path

    def module(ref):
        path = source(ref)
        check(path.suffix.lower() == ".dll", "Expected launch DLL")
        ref["file"] = "native/" + relative(ref["file"])
        modules.append((ref["file"], path))

    program = request["program"]
    path = source(program) if "file" in program else local(receipt.parent, "program.ir.json")
    file = sink.add(bundle.PROGRAM, path)
    check(sink.files[bundle.PROGRAM]["sha256"] == program["sha256"], "Program digest mismatch")
    program["file"] = bundle.PROGRAM
    ir = document(file, 128 << 20)
    bundle.check_portable(ir)
    renderer = ir["format"] in RENDERERS
    avatar, builtins = scene_inputs(request, receipt, project, not renderer and not bundle.compute_only(ir))
    packages = {}
    if renderer:
        packages = renderer_packages.passes(ir, path.parent, sink, "authoring/")
        gather_renderer(sink, ir, path.parent)
    else:
        ir = bundle.program(file.read_bytes())
        bundle.gather_shaders(sink, ir, path.parent, binary, builtins=builtins)
        bundle.gather_assets(sink, ir, [path.parent, path.parent.parent, binary, receipt.parent], avatar=avatar)

    selection = request.get("solver")
    for ref in request["modules"]:
        module(ref)
    if isinstance(selection, dict):
        module(selection)
    physical, actors = gather_bindings(sink, request, receipt, project)
    gather_replay(sink, request, receipt, project)
    needs = physical or (not renderer and bundle.needs_solver(ir))
    check(not needs or selection != "none", "Disabled solver is required by the frozen program")
    default_solver = selection == "physx" or (selection is None and needs)
    native = bundle.gather_native(sink, binary, work, sdk, crt, default_solver, entry=ENTRY, modules=modules)
    if isinstance(selection, dict):
        native["solver"] = "project"
    for ref in [*request["modules"], *([selection] if isinstance(selection, dict) else [])]:
        check(sink.files[ref["file"]]["sha256"] == ref["sha256"], "Launch module digest mismatch")
    request["project"] = "."
    payload = write_json(request)
    check(len(payload.encode("utf-8")) <= 1 << 20, "Frozen launch exceeds size limit")
    sink.add(RECEIPT, payload)
    extra = bundle.gather_notices(sink, work, sdk, notices, native["physx"] is not None)
    sink.add("README.txt", "Run studio_host.exe launch.json from this writable folder.\r\n"
             "Use studio_host.exe --check launch.json to validate before playback.\r\n"
             "Only run trusted projects and modules. External dependencies and third-party "
             "notices are listed in launch-bundle.json and licenses/.\r\n"
             "This inventory does not grant redistribution rights for the project or its modules.\r\n")
    info = dict(format=FORMAT, version=1, entry=ENTRY, receipt=RECEIPT, contracts=request["contracts"],
                programFormat=ir["format"], native=native, actors=actors, additionalNotices=extra,
                files=sink.files)
    if packages:
        info["renderPasses"] = packages
    (folder / INVENTORY).write_text(write_json(info), encoding="utf-8")
    return verify(folder)


def verify(folder):
    """Audit a pristine package offline without executing or extracting files."""
    info = document(local(folder, INVENTORY), bundle.MAX_MANIFEST)
    bundle.check_portable(info)
    check(info["format"] == FORMAT and info["version"] == 1 and
          info["entry"] == ENTRY and info["receipt"] == RECEIPT, "Invalid launch bundle")
    files = info["files"]
    check(len(files) <= bundle.MAX_FILES and len({name.casefold() for name in files}) == len(files),
          "Invalid or ambiguous launch inventory")
    expected = {ENTRY, RECEIPT, bundle.PROGRAM, "README.txt"}
    native = info["native"]
    expected.update(native["imports"])
    labels = (*bundle.selected_notices(native["physx"] is not None),
              "cgltf", "ozz", "fpng", "SDL3", "VMA", "Vulkan-Headers", "GLM-Sun", "GLM", "SPIRV-Reflect")
    expected.update(f"licenses/{name}.txt" for name in labels)
    expected.update(info["additionalNotices"])
    if any(bundle.BUILTINS.get(row["sha256"], "").startswith("Grab3D") for row in files.values()):
        expected.update(("licenses/Grab3D.txt", "licenses/Asset-credits.txt"))
    check(expected <= set(files), "Missing required native file or notice")
    members = set()
    for p in folder.rglob("*"):
        attrs = getattr(p.lstat(), "st_file_attributes", 0)
        check(not p.is_symlink() and not attrs & stat.FILE_ATTRIBUTE_REPARSE_POINT, "Linked launch member")
        if not p.is_dir():
            check(p.is_file(), "Unexpected launch member")
            members.add(p.relative_to(folder).as_posix())
    check(members == set(files) | {INVENTORY}, "Unexpected or missing launch package files")
    for name, row in files.items():
        file = local(folder, name)
        check(0 < row["bytes"] <= bundle.MAX_FILE and row["bytes"] == file.stat().st_size and
              row["sha256"] == sha(file), f"Launch package digest mismatch: {name}")
    for name, deps in native["imports"].items():
        check(deps == bundle.imports(local(folder, name)), f"Changed dependencies for {name}")
    request = document(local(folder, RECEIPT), 1 << 20)
    bundle.check_portable(request)
    check(request["project"] == "." and request["contracts"] == info["contracts"] and
          request["program"]["file"] == bundle.PROGRAM, "Invalid frozen launch receipt")
    check_scene_inputs(request, folder, files, info["programFormat"])
    program = local(folder, bundle.PROGRAM)
    ir = document(program, 128 << 20)
    check(info["programFormat"] == ir["format"], "Incorrect frozen program format")
    packages = {}
    if ir["format"] in RENDERERS:
        packages = renderer_packages.passes(ir, program.parent, prefix="authoring/")
        renderer_packages.shaders(ir, program.parent)
    check(info.get("renderPasses", {}) == packages, "Stale render pass package records")
    allowed = set(native["imports"]) | renderer_packages.libraries(packages)
    check(all(not name.lower().endswith(".dll") or name in allowed for name in files),
          "Unselected DLL in launch package")
    _, _, replay = selected_input(request, "--command-replay")
    if replay is not False:
        check(replay == TAPE and TAPE in files and files[TAPE]["bytes"] <= TAPE_LIMIT and
              files[TAPE]["sha256"] == request.get(TAPE_DIGEST), "Invalid frozen command tape")
    refs = [request["program"], *request["modules"]]
    if isinstance(request.get("solver"), dict):
        refs.append(request["solver"])
    for ref in refs:
        check(files[checked_name(ref["file"])]["sha256"] == ref["sha256"], "Stale launch input")
    roots = {ENTRY, *(ref["file"] for ref in refs[1:])}
    if native["solver"] == "module":
        roots.add(bundle.SOLVER)
    imports = native["imports"]
    check(roots <= set(imports), "Missing native launch registration")
    included = set()
    external = set()
    omitted = set(native.get("omittedDelayImports", ()))
    check(omitted <= bundle.PHYSX, "Unknown deferred dependency")
    while roots:
        name = roots.pop()
        if name in included:
            continue
        included.add(name)
        immediate = bundle.imports(local(folder, name), include_delay=False) if name == ENTRY else imports[name]
        for dep in imports[name]:
            if dep in bundle.RUNTIME:
                target = bundle.RUNTIME[dep]
                if dep not in immediate and target in omitted:
                    continue
            elif bundle.CRT.fullmatch(dep) and dep in imports:
                target = dep
            elif (dep == "vulkan-1.dll" or bundle.CRT.fullmatch(dep) or
                  dep.startswith("api-ms-win-") or dep[:-4] in bundle.SYSTEM):
                external.add(dep)
                continue
            else:
                raise ValueError(f"Unknown dependency {name} -> {dep}")
            check(target in imports, f"Missing dependency {name} -> {target}")
            roots.add(target)
    check(included == set(imports) and sorted(external) == native["external"], "Incomplete launch closure")
    return info


def freeze(receipt, dest, **options):
    check(not dest.exists(), "Launch output already exists")
    dest.parent.mkdir(parents=True, exist_ok=True)
    stage_dir = Path(tempfile.mkdtemp(prefix="launch-freeze-", dir=dest.parent))
    try:
        info = stage(receipt.resolve(strict=True), stage_dir, **options)
        stage_dir.rename(dest)
        return info
    finally:
        if stage_dir.is_dir():
            shutil.rmtree(stage_dir)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="prepared launch.json or --verify folder")
    parser.add_argument("--verify", action="store_true")
    parser.add_argument("--out", type=Path)
    parser.add_argument("--bin", type=Path)
    parser.add_argument("--work", type=Path, default=Path(os.environ.get("FRAME_WORK", ROOT.parent/"engine-work")))
    parser.add_argument("--sdk", type=Path, default=os.environ.get("VULKAN_SDK"))
    parser.add_argument("--crt", type=Path)
    parser.add_argument("--notice", type=Path, action="append", default=[])
    args = parser.parse_args()
    if args.verify:
        info = verify(args.source)
    else:
        if not args.sdk or not args.out:
            parser.error("Freezing requires --out and --sdk or VULKAN_SDK")
        info = freeze(args.source, args.out, binary=args.bin or args.work/"build/studio/bin",
                      work=args.work, sdk=args.sdk, crt=args.crt, notices=args.notice)
    print(f"Verified {len(info['files'])} files, provider={info['native']['solver']}, "
          f"modules={len(info['native']['imports'])}, program={info['programFormat']}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError) as exc:
        sys.exit(f"Cannot freeze launch: {exc}")
