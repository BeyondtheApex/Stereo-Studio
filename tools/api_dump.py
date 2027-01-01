"""Build an isolated LunarG trace layer for diagnostics, never for the player."""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]
PROJECT = "VulkanTools-1.4.370.0"
SOURCES = {
    "Vulkan-Headers-v1.4.370": ("KhronosGroup/Vulkan-Headers", "ca4ece43971296ea761ab4d80425b2bdc142db71"),
    "Vulkan-Utility-Libraries-v1.4.370": ("KhronosGroup/Vulkan-Utility-Libraries", "aefc25539c2546f67f1ec12c723d339e237e62a1"),
    "valijson-v1.0.2": ("tristanpenman/valijson", "0b4771e273a065d437814baf426bcfcafec0f434"),
    PROJECT: ("LunarG/VulkanTools", "3a5c295b116774aa7629e54f579a46d9a1c57659"),
}
MANIFEST = "VkLayer_api_dump.json"


def build_dir(env):
    return Path(env.get("FRAME_WORK", ROOT.parent/"engine-work")).resolve()/"build"/"tools-api-dump"


def identity(path):
    layer = json.loads(path.read_text(encoding="utf-8-sig"))["layer"]
    if layer["name"] != "VK_LAYER_LUNARG_api_dump":
        raise ValueError(f"Expected the API dump layer at {path}")
    dll = (path.parent/layer["library_path"]).resolve(strict=True)
    return dict(api=layer["api_version"], manifest=sha256(path.read_bytes()).hexdigest(),
                library=sha256(dll.read_bytes()).hexdigest())


def configure(folder, env):
    """Prepend only the selected API dump manifest. Keep the SDK validation layer."""
    explicit = env.get("STUDIO_API_DUMP_DIR")
    path = (Path(explicit) if explicit else build_dir(env)/PROJECT/"layersvt")/MANIFEST
    if not explicit and not path.is_file():
        return dict(env)
    path = path.resolve(strict=True)
    stamp = identity(path)
    if not explicit and stamp["api"] != "1.4.370":
        raise ValueError(f"Unexpected local trace layer {path}")
    (folder/"layer.json").write_text(json.dumps(stamp, indent=2)+"\n", encoding="utf8")
    # VK_LAYER_PATH takes precedence over VK_ADD_LAYER_PATH. Preserve
    # caller-specified search directories on the selected variable.
    key = "VK_LAYER_PATH" if env.get("VK_LAYER_PATH") else "VK_ADD_LAYER_PATH"
    out = dict(env)
    out[key] = os.pathsep.join(filter(None, (str(path.parent), env.get(key))))
    return out


def build(jobs):
    import fetch
    base = build_dir(os.environ)
    prefix = base/"installed"
    for name, pin in SOURCES.items():
        fetch.checkout((name, pin))
        destination = base/name
        args = ["cmake", "-G", "Ninja", "-S", fetch.deps/name, "-B", destination,
                "-DCMAKE_POLICY_VERSION_MINIMUM=3.5", "-DCMAKE_BUILD_TYPE=Release",
                "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded", f"-DCMAKE_INSTALL_PREFIX={prefix}",
                f"-DCMAKE_PREFIX_PATH={prefix}"]
        target = "install"
        if name == PROJECT:
            target = "VkLayer_api_dump"
            args += ["-DBUILD_TESTS=OFF", "-DBUILD_APIDUMP=ON", "-DBUILD_SCREENSHOT=OFF",
                     "-DBUILD_MONITOR=OFF", "-DBUILD_LAYERMGR=OFF", "-DSTATIC_LINK_MSVC_RUNTIME_LIBRARY=ON"]
        subprocess.run(args, check=True)
        subprocess.run(["cmake", "--build", destination, "--target", target, "--parallel", str(jobs)], check=True)
    print(identity(base/PROJECT/"layersvt"/MANIFEST))


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--jobs", type=int, default=5)
    build(cli.parse_args().jobs)
