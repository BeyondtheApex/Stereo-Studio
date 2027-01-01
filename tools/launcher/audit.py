"""Reconcile a pristine native launch with the local, locked Release build.
No downloads, no player execution and no SDK source edits.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT/"tools"))
import build_sdk
import bundle
from bundle import check, sha
from launcher.freeze import ENTRY, INVENTORY, verify
import physx_lock


def cache(build):
    entries = {}
    for row in (build/"CMakeCache.txt").read_text(encoding="utf8").splitlines():
        if row and not row.startswith(("#", "//")) and "=" in row:
            key, _, value = row.partition("=")
            entries[key.split(":")[0]] = value
    check(entries["CMAKE_BUILD_TYPE"].casefold() == "release", "Expected a Release configuration")
    return entries


def repository(folder, expected):
    def git(*args):
        return subprocess.check_output(["git", "-C", folder, *args], text=True).strip()

    check(git("rev-parse", "HEAD") == expected, f"{folder.name}: revision changed")
    check(not git("status", "--porcelain", "--untracked-files=no"), f"{folder.name}: tracked files changed")
    return {"revision": expected, "tree": git("rev-parse", "HEAD^{tree}")}


def authoring(work):
    source = ROOT/"authoring"
    package = json.loads((source/"package.json").read_bytes())
    pin = package["devDependencies"]["typescript"]
    lock = json.loads((source/"package-lock.json").read_bytes())["packages"]
    check(lock[""]["devDependencies"]["typescript"] == lock["node_modules/typescript"]["version"] == pin,
          "TypeScript package lock disagreement")
    settings = json.loads((source/"tsconfig.json").read_bytes())["compilerOptions"]
    check(all(settings.get(k) is True for k in ("strict", "noEmitOnError", "noUncheckedIndexedAccess")),
          "Strict TypeScript is required")
    check(settings["paths"]["studio"] == ["./sdk.ts"] and
          settings["paths"]["studio/launcher"] == ["./launcher.d.ts"], "Wrong public TypeScript bindings")
    # Select in the same order as authoring/build.mjs. Global tsc is never used.
    for base in (work/"authoring", source, work/"authoring"/("compiler-"+pin)):
        root = base/"node_modules/typescript"
        if ((root/"package.json").is_file() and (root/"bin/tsc").is_file() and
                json.loads((root/"package.json").read_bytes())["version"] == pin):
            return dict(version=pin, compiler=sha(root/"lib/_tsc.js"),
                        lock=sha(source/"package-lock.json"), config=sha(source/"tsconfig.json"),
                        sdk={f: sha(source/f) for f in ("build.mjs", "sdk.ts", "launch.ts", "launcher.d.ts",
                                                      "diagnostics.mjs", "locations.ts", "domain.mjs", "pass-manifest.mjs")})
    raise ValueError(f"Missing local TypeScript {pin}")


def physics(work, info, build, sdk):
    revision = physx_lock.check(work/"deps/px")
    source = work/"build/px"
    cfg = cache(source)
    check(Path(cfg["CMAKE_HOME_DIRECTORY"]).samefile(work/"deps/px/physx"),
          "SDK built from another checkout")
    flags = {k: cfg[k] for k in ("PX_GENERATE_VULKAN_PROJECTS", "PX_GENERATE_GPU_PROJECTS",
             "PX_GENERATE_STATIC_LIBRARIES", "NV_USE_STATIC_WINCRT", "PX_BUILDSNIPPETS", "PX_BUILDPVDRUNTIME")}
    check(flags.pop("PX_GENERATE_VULKAN_PROJECTS") == "ON" and set(flags.values()) == {"OFF"},
          "Unexpected PhysX build settings")
    check(Path(cfg["PX_SLANGC"]).samefile(sdk/"Bin/slangc.exe") and
          Path(cfg["PX_SPIRV_VAL"]).samefile(sdk/"Bin/spirv-val.exe"), "SDK shader tools differ from player")
    _, _, modules = build_sdk.verify_release(source, revision)
    check(build_sdk.modules(build/"bin") == modules, "Installed PhysX differs from SDK release")
    omitted = set(info["native"].get("omittedDelayImports", []))
    for name, digest in modules.items():
        if name not in omitted:
            check(info["files"][name]["sha256"] == digest, f"Shipped PhysX differs from SDK release: {name}")
    return dict(revision=revision, modules=modules, branch=physx_lock.branch,
                flags={k: cfg[k] for k in (*flags, "PX_GENERATE_VULKAN_PROJECTS")})


def audit(build, folder):
    info = verify(folder)
    cfg = cache(build)
    work = Path(cfg["STUDIO_WORK"])
    sdk = Path(cfg["Vulkan_INCLUDE_DIR"]).parent
    solver = cfg["STUDIO_PHYSICS_PROVIDER"].lower()
    check(Path(cfg["CMAKE_HOME_DIRECTORY"]).samefile(ROOT), "Build belongs to another engine tree")
    check(Path(cfg["STUDIO_ENTT_SOURCE"]).samefile(work/"deps/entt"), "EnTT source differs from lock")
    check(Path(cfg["SLANGC"]).samefile(sdk/"Bin/slangc.exe") and Path(cfg["VAL"]).samefile(sdk/"Bin/spirv-val.exe")
          and Path(cfg["Vulkan_LIBRARY"]).samefile(sdk/"Lib/vulkan-1.lib"), "Inconsistent shader toolchain")
    commands = json.loads((build/"compile_commands.json").read_bytes())
    units = [row for row in commands if Path(row["file"]).name in ("Device.cpp", "Host.cpp")
             and Path(row["file"]).is_relative_to(ROOT/"src")]
    check({Path(row["file"]).name for row in units} == {"Device.cpp", "Host.cpp"} and
          all(any("std:c++"+s in r["command"] for s in ("latest", "23")) for r in units),
          "Missing C++23 host/device compiler settings")
    library = info["native"]
    enabled = library["physx"] is not None
    check(library["solver"] in {solver, "none", "project"}, "Solver registration differs from build")
    files = info["files"]
    for name in (ENTRY, "SDL3.dll", *([bundle.SOLVER] if bundle.SOLVER in files else [])):
        check(sha(build/"bin"/name) == files[name]["sha256"], f"{name} did not come from this build")
    check(sha(sdk/"Bin/SDL3.dll") == files["SDL3.dll"]["sha256"], "Incorrect SDK SDL3")
    check(not any(Path(f).suffix.lower() in {".ts", ".tsp", ".mjs", ".cjs", ".slang", ".slangh"}
                  or "node_modules" in Path(f).parts for f in files), "Unexpected authoring source in native package")
    if enabled:
        pin = info["native"]["physx"]
        check(pin == dict(branch=physx_lock.branch, base=physx_lock.baseline, commit=physx_lock.baseline,
                          patches=[]), "Package and SDK revision disagree")
    with tempfile.TemporaryDirectory() as tmp:
        sink = bundle.Sink(Path(tmp))
        bundle.gather_notices(sink, work, sdk, (), physics=enabled)
        for path, record in sink.files.items():
            check(record == files.get(path), f"Unexpected notice contents for {path}")
    pins = json.loads((ROOT/"dependencies.json").read_bytes())
    deps = {k: repository(work/"deps"/k, v[1]) for k, v in pins.items() if k != "px"}
    if cfg["STUDIO_CHARACTER_OZZ_ROOT"]:
        deps["ozz"] = repository(Path(cfg["STUDIO_CHARACTER_OZZ_ROOT"]), "744eb9d99f606eda849acb0b1204f7a3dc20bca1")
    if enabled:
        deps["px"] = physics(work, info, build, sdk)
    tools = {f: sha(sdk/f) for f in ("Include/vma/vk_mem_alloc.h", "Include/vulkan/vulkan_core.h",
                                     "Source/SPIRV-Reflect/spirv_reflect.c", "Bin/slangc.exe", "Bin/spirv-val.exe")}
    return dict(verified=True, inventory=sha(folder/INVENTORY), sourcePins=sha(ROOT/"dependencies.json"),
                build=dict(provider=solver, sdk=sdk.name, tools=tools, compiler=sha(Path(cfg["CMAKE_CXX_COMPILER"])),
                           cxx23=len(units), ozz="ozz" in deps), authoring=authoring(work), dependencies=deps,
                requiredNotices=sink.files, otherNotices=sorted(set(n for n in files if n.startswith("licenses/"))
                                                                - set(sink.files)),
                native={n: files[n]["sha256"] for n in library["imports"]}, external=library["external"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--package", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    result = audit(args.build, args.package)
    with args.out.open("x", encoding="utf8") as out:
        json.dump(result, out, ensure_ascii=False, indent=2)
        out.write("\n")
    print("Verified locked build,", len(result["requiredNotices"]), "required notices")
