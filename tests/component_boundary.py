"""Audit actual component sources, recursively included project headers and binary imports."""
from pathlib import Path
import re
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "src"
sys.path.insert(0, str(ROOT / "tools"))
from bundle import imports

RULES = {
    "renderer": (
        {"studio_renderer", "studio_gpu_graph", "studio_digest"},
        {"Vulkan::Vulkan", "studio_json", "studio_spirv_reflect", "bcrypt"},
        {"gpu", "renderer", "core", "contracts"},
    ),
    "runtime": (
        {"studio_runtime_core"},
        {"enkiTS", "SPSCQueue::SPSCQueue", "EnTT::EnTT", "studio_json"},
        {"runtime", "core", "contracts", "native"},
    ),
}
INCLUDES = re.compile(r'^\s*#\s*include\s*["<]([^">]+)[">]', re.MULTILINE)
FORBIDDEN = ("physx", "openxr", "sdl", "pxphysics", "character/", "ozz/")
INTERFACE = re.compile(r"^\$<LINK_ONLY:([^>]+)>$")


def require(test, message):
    if not test:
        raise ValueError(message)


def check(name, rows, root=SRC):
    targets, permitted, directories = RULES[name]
    forbidden = FORBIDDEN + (("entt/", "rigtorp/") if name == "renderer" else ("vulkan/", "vma/"))
    seen, sources = set(), set()
    for row in rows:
        target, field, entries = row.split("|", 2)
        require(target in targets, f"Unexpected target {target}")
        for item in filter(bool, entries.split(";")):
            if field == "SOURCES":
                path = (root.parent / item).resolve()
                if path.suffix.lower() in (".cpp", ".c", ".cxx", ".hpp", ".h"):
                    seen.add(target)
                    sources.add(path)
            else:
                dep = INTERFACE.sub(r"\1", item)
                require(dep in permitted | targets, f"{target} {field} pulls in {dep}")
    require(seen == targets, f"Missing component targets {targets - seen}")
    visited = set()
    while sources:
        path = sources.pop()
        if path in visited:
            continue
        visited.add(path)
        require(path.is_relative_to(root) and path.relative_to(root).parts[0] in directories,
                f"Cross-component source or include {path}")
        foreign = "RendererIR" if name == "runtime" else "RuntimeIR"
        require(not path.name.startswith(foreign), f"Cross-component contract {path}")
        for include in INCLUDES.findall(path.read_text(encoding="utf-8-sig")):
            require(not include.lower().startswith(forbidden),
                    f"Unexpected third-party include {include} in {path}")
            for parent in (path.parent, root):
                ref = (parent / include).resolve()
                if ref.is_file():
                    sources.add(ref)
                    break
    return len(visited)


def rejects(rows, root, expected, name="renderer"):
    try:
        check(name, rows, root)
    except ValueError as err:
        if expected in str(err):
            return
        raise
    raise ValueError(f"Accepted a forbidden {name} dependency")


def negative_cases():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp) / "src"
        for directory in ("gpu", "core", "runtime"):
            (root / directory).mkdir(parents=True)
        (root / "gpu/test.cpp").write_text('#include "core/view.hpp"')
        (root / "runtime/world.hpp").write_text("")
        (root / "core/view.hpp").write_text('#include "../runtime/world.hpp"')
        rows = [f"{name}|SOURCES|src/gpu/test.cpp" for name in RULES["renderer"][0]]
        rejects(rows, root, "Cross-component")
        rejects([*rows, "studio_gpu_graph|INTERFACE_LINK_LIBRARIES|$<LINK_ONLY:studio_physics>"],
                root, "studio_physics")
        (root / "core/view.hpp").write_text("#include <entt/entity/registry.hpp>")
        rejects(rows, root, "entt/")

        runtime = ["studio_runtime_core|SOURCES|src/runtime/world.hpp"]
        rejects([*runtime, "studio_runtime_core|LINK_LIBRARIES|studio_renderer"],
                root, "studio_renderer", "runtime")
        (root / "runtime/world.hpp").write_text('#include "gpu/test.cpp"')
        rejects(runtime, root, "Cross-component", "runtime")
        (root / "runtime/world.hpp").write_text("#include <vulkan/vulkan.h>")
        rejects(runtime, root, "vulkan/", "runtime")
        (root / "contracts").mkdir()
        (root / "contracts/RendererIR.hpp").write_text("")
        (root / "contracts/RuntimeIR.hpp").write_text("")
        (root / "runtime/world.hpp").write_text('#include "contracts/RendererIR.hpp"')
        (root / "core/view.hpp").write_text('#include "contracts/RuntimeIR.hpp"')
        rejects(runtime, root, "Cross-component contract", "runtime")
        rejects(rows, root, "Cross-component contract")


# Audit every GPU file, including optional code excluded from a given CMake
# target. Integration-only record sources, character inputs and world formats
# belong to the bridge. Native renderer clients need no application SDK.
COMMANDS = re.compile(
    r'\b(?:vkCmd(?:Bind\w+|Push\w+|Draw\w*|Dispatch\w*|TraceRays\w*|(?:Begin|End)Render\w+|Set(?!Event|Checkpoint)\w+)'
    r'|vk(?:Create|Destroy)(?:GraphicsPipelines|ComputePipelines|RayTracingPipelines\w+'
    r'|Shader\w+|Descriptor\w+|Pipeline\w*|Sampler)'
    r'|vkUpdateDescriptorSets|vkAllocateDescriptorSets)\s*\(')
NATIVE = {".cpp", ".inl", ".hpp", ".h", ".cxx", ".c", ".cc", ".hh", ".hxx"}


# All hosts, including the optional solver provider, record through the same
# primitive operations. Guard the implementation sites, not the names of wrappers.
PROGRAM_CALLS = (
    "vkCreateDescriptorSetLayout", "vkCreatePipelineLayout", "vkCreateShaderModule",
    "vkCreateComputePipelines", "vkCmdBindPipeline", "vkCmdBindDescriptorSets", "vkCmdPushConstants",
    "vkCmdDispatch", "vkCmdDispatchIndirect", "spvReflectCreateShaderModule",
)
PROGRAM_USE = re.compile(r"\b(" + "|".join(PROGRAM_CALLS) + r")\s*\(")


def check_programs(root):
    sites = {call: [] for call in PROGRAM_CALLS}
    for file in root.rglob("*"):
        if file.suffix not in NATIVE:
            continue
        for call in PROGRAM_USE.findall(file.read_text(encoding="utf-8-sig")):
            sites[call].append(file.relative_to(root))
    for call, files in sites.items():
        require(len(files) == 1 and files[0].parts[0] == "gpu",
                f"Expected one GPU implementation of {call}, got {files}")


def program_cases():
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        (root / "gpu").mkdir()
        source = root / "gpu/program.hpp"
        source.write_text("\n".join(f"{call}(device);" for call in PROGRAM_CALLS))
        check_programs(root)
        moved = root / "provider.cpp"
        for call in PROGRAM_CALLS:
            moved.write_text(f"{call}\n(device);")
            try:
                check_programs(root)
            except ValueError as error:
                require(call in str(error), str(error))
            else:
                raise ValueError(f"Duplicate {call} escaped the GPU boundary")


def check_adapters(root=SRC):
    seen = set()
    queue = [p for d in ("gpu", "renderer") for p in (root / d).rglob("*") if p.suffix in NATIVE]
    require(queue, "Missing GPU sources")
    while queue:
        file = queue.pop()
        if file in seen:
            continue
        seen.add(file)
        require(file.is_relative_to(root) and file.relative_to(root).parts[0] in RULES["renderer"][2]
                and file.name not in {"Gpu.hpp", "RuntimeIR.hpp", "RuntimeIRJson.hpp"},
                f"Application dependency in GPU source {file}")
        for name in INCLUDES.findall(file.read_text(encoding="utf-8-sig")):
            require(not name.lower().startswith(FORBIDDEN + ("entt/", "rigtorp/")),
                    f"Unexpected GPU include {name} in {file}")
            for parent in (file.parent, root):
                ref = (parent / name).resolve()
                if ref.is_file():
                    queue.append(ref)
                    break
    bridge = root / "bridge"
    adapters = [p for p in bridge.rglob("*") if p.suffix in NATIVE]
    # Only the two cold loaders form a path from a verified module digest.
    loaders = {bridge / "SceneShaders.cpp", bridge / "compute/Asset.cpp"}
    for file in adapters:
        code = file.read_text(encoding="utf-8-sig")
        require(not COMMANDS.search(code), f"Direct pipeline recording in {file}")
        if file in loaders:
            code = re.sub(r'\b\w+\s*\+\s*(?:\(\s*\w+\s*\?\s*)?"\.spv"', '', code)
        require(".spv" not in code, f"Unexpected shader path in {file}")
    for name in ("scene/SceneRenderer.cpp", "ScenePrograms.hpp", "compute/Execution.cpp"):
        require((bridge / name).is_file(), f"Missing bridge {name}")
    return len(seen), len(adapters)


def adapter_cases():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp).resolve()
        for directory in ("gpu", "renderer", "runtime", "bridge/scene", "bridge/compute"):
            (root / directory).mkdir(parents=True)
        gpu = root / "gpu/device.hpp"
        app = root / "bridge/scene/SceneRenderer.cpp"
        draw = root / "bridge/compute/Execution.cpp"
        loader = root / "bridge/compute/Asset.cpp"
        for name in ("runtime/world.hpp", "bridge/ScenePrograms.hpp"):
            (root / name).write_text("")
        for file in (gpu, app, draw, loader):
            file.write_text("")
        for file, code, expected in (
            (gpu, '#include "../runtime/world.hpp"', "Application dependency"),
            (app, "vkCmdDraw(cmd);", "Direct pipeline"),
            (app, "vkCreateGraphicsPipelines (dev);", "Direct pipeline"),
            (app, 'open("fixed.spv");', "Unexpected shader"),
            (draw, "vkCmdBindVertexBuffers(cmd, 0, 1, &v, &offset);", "Direct pipeline"),
            (draw, "vkCmdDrawIndexed(cmd, 3, 1, 0, 0, 0);", "Direct pipeline"),
            (draw, "vkCmdTraceRaysKHR(cmd, ...);", "Direct pipeline"),
            (draw, "vkCmdBeginRenderingKHR(cmd, ...);", "Direct pipeline"),
            (draw, 'open(key + ".spv");', "Unexpected shader"),
            (loader, 'open("fixed.spv");', "Unexpected shader"),
            (loader, 'open("fixed" + ".spv");', "Unexpected shader"),
        ):
            file.write_text(code)
            try:
                check_adapters(root)
            except ValueError as error:
                require(expected in str(error), str(error))
            else:
                raise ValueError(f"Uncaught GPU/bridge boundary violation in {file}")
            file.write_text("")
        app.write_text("vkCmdSetEvent2(cmd, event, dep); bridge::bindScene();")
        draw.write_text("render::Draw{count}.record(cmd);")
        loader.write_text('readShader(path / (key + ".spv"), key, entry);')
        check_adapters(root)


def main(name, manifest, executable):
    negative_cases()
    if name == "renderer":
        adapter_cases()
        program_cases()
        check_programs(SRC)
        gpu, adapters = check_adapters()
        print(f"module inventory: {gpu} transitive GPU files and {adapters} bridge files")
    count = check(name, Path(manifest).read_text(encoding="utf-8-sig").splitlines())
    dependencies = imports(Path(executable)) if sys.platform == "win32" else []
    for module in dependencies:
        require(not module.startswith(FORBIDDEN), f"Unexpected dependency {module}")
    if name == "runtime":
        require("vulkan-1.dll" not in dependencies, "A non-graphical Runtime must not load Vulkan")
    print(f"{name}: checked {count} sources and headers, imports {dependencies}")


if __name__ == "__main__":
    main(*sys.argv[1:])
