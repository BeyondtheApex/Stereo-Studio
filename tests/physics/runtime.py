"""Run the standalone Runtime solver client without sibling libraries or SDK search paths."""
import argparse
import hashlib
import json
import re
import struct
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from build_sdk import MODULES
from bundle import imports

PROVIDER = "studio_physx.dll"


def require(value, why):
    if not value:
        raise ValueError(why)


def exercise(binary, provider):
    # Also inspect delay imports. A disabled solver cannot silently import any
    # of these libraries while relying on process-global search paths.
    forbidden = ("vulkan", "openxr", "sdl", "physx", "studio_physx", "studio_renderer")
    bad = sorted(lib for lib in imports(binary) if lib.startswith(forbidden))
    require(not bad, f"Headless host imports {bad}")
    env = dict(os.environ)
    env.pop("VULKAN_SDK", None)
    env.pop("VK_ADD_LAYER_PATH", None)
    env["PATH"] = str(Path(os.environ["SystemRoot"]) / "System32")
    with tempfile.TemporaryDirectory(prefix="runtime solver ") as name:
        folder = Path(name)
        exe = Path(shutil.copy2(binary, folder))
        module = folder / PROVIDER

        def run(*args, rejected=None):
            child = subprocess.run([exe, *args], cwd=folder, env=env, timeout=30, stdout=subprocess.PIPE,
                                   stderr=subprocess.STDOUT, encoding="utf-8", errors="replace")
            log = child.stdout
            if rejected:
                require(child.returncode == 1 and rejected in log, f"Expected rejection {rejected}: {log}")
                return
            require(child.returncode == 0 and "ticks=240 edges=2 early_rejected=1 renderer=0 module_after=0" in log,
                    f"Logic process failed ({child.returncode}): {log}")
            print(log.strip())

        print("standalone", hashlib.sha256(exe.read_bytes()).hexdigest())
        run()
        run("--live", rejected="STUDIO_PHYSICS_PROVIDER=NONE")
        run("--module", module, rejected="Cannot load solver provider or dependency")
        if provider is not None:
            for lib in (PROVIDER, *MODULES):
                shutil.copy2(provider / lib, folder / lib)
            # Installation alone must not activate the provider.
            run()
            run("--module", module)
        print("No linked graphics, XR or SDK dependency. Missing and implicit registration rejected.")



def controls(opts):
    repo = opts.author.resolve().parents[2]
    env = dict(os.environ)
    for key in ("VULKAN_SDK", "VK_ADD_LAYER_PATH", "FRAME_WORK", "NODE_PATH"):
        env.pop(key, None)
    env["PATH"] = str(Path(os.environ["SystemRoot"]) / "System32")
    with tempfile.TemporaryDirectory(prefix="runtime 录制 ") as name:
        root = Path(name)
        capture = root / "拍摄"
        moved = root / "搬移 后"
        capture.mkdir()
        moved.mkdir()
        ir = capture / "runtime.ir.json"
        subprocess.run([opts.node, repo / "authoring/build.mjs", "--runtime", opts.author, "--out", ir],
                       cwd=repo, check=True, timeout=85)
        for src in (opts.client, opts.observer):
            shutil.copy2(src, capture)
        source = opts.provider_dir or opts.client.parent
        mode = opts.mode
        origin = ["--record", "take.sscp"]
        if mode != "NONE" or opts.provider_dir:
            libs = list(MODULES)
            if mode != "BUILTIN":
                libs.append(PROVIDER)
            for lib in libs:
                shutil.copy2(source / lib, capture)
            if mode == "NONE":
                origin.extend(["--module", capture / PROVIDER])
            else:
                origin.append("--live")

        def run(folder, args, rejection=None):
            exe = folder / opts.client.name
            child = subprocess.run([exe, "--program", "runtime.ir.json", folder / opts.observer.name, *args],
                                 cwd=folder, env=env, timeout=30, stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT, encoding="utf-8", errors="replace")
            log = child.stdout
            if rejection:
                require(child.returncode == 1 and rejection in log, f"Expected {rejection}: {log}")
                return
            match = re.search(r"motion=([0-9a-f]{64})", log)
            require(child.returncode == 0 and match and "feedback=240 pressure=1 stale=1" in log and
                    "ticks=240 edges=2 early_rejected=1 renderer=0 module_after=0" in log,
                    f"Control process failed ({child.returncode}): {log}")
            if folder == moved:
                require("live=0 external=0" in log and "sdk_after=0" in log, f"Replay loaded SDK: {log}")
            print(log.strip())
            return match.group(1)

        digest = run(capture, origin)
        for entry in (opts.client.name, opts.observer.name, ir.name, "take.sscp"):
            shutil.copy2(capture / entry, moved)
        # The capture tree has no role in the second process. Rename it to
        # ensure any accidental absolute reference to it is invalid.
        capture.rename(root / "archived")
        replay = ["--replay", "take.sscp"]
        require(run(moved, replay) == digest, "Relocated motion differs from capture")
        clip = moved / "take.sscp"
        original = clip.read_bytes()
        require(hashlib.sha256(original[:-32]).digest() == original[-32:], "Wrong recording digest")

        def broken(payload, reason):
            clip.write_bytes(payload + hashlib.sha256(payload).digest())
            run(moved, replay, reason)

        clip.write_bytes(original[:-1])
        run(moved, replay, "Invalid solver recording size")
        clip.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
        run(moved, replay, "Damaged solver recording")
        raw = original[:-32]
        broken(raw[:4] + struct.pack("<I", 0) + raw[8:], "Unsupported solver recording")
        broken(raw[:8] + struct.pack("<I", 2 ** 32-1) + raw[12:], "Invalid solver recording length")
        broken(raw[:12] + struct.pack("<I", 0x7fc00000) + raw[16:], "Non-finite solver recording scalar")
        broken(raw[:16] + struct.pack("<I", 2) + raw[20:], "Invalid solver recording flag")
        broken(raw + b"\x00" * 4, "Trailing solver recording bytes")
        broken(raw[:-4], "Truncated solver recording")
        # 12-byte header, 68-byte scene, 216-byte initial state, 44-byte input.
        start = 12 + 68 + 216
        broken(raw[:start + 44] + struct.pack("<I", 2 ** 32-1) + raw[start + 48:], "Invalid solver recording controls")
        clip.write_bytes(original)
        document = moved / ir.name
        plan = json.loads(document.read_text(encoding="utf-8"))

        def invalid(field, word, reason):
            data = json.loads(json.dumps(plan))
            data["columns"][-1][field][word[0]] = word[1]
            document.write_text(json.dumps(data), encoding="utf-8")
            run(moved, replay, reason)

        invalid("words", (5, 2), "Invalid Runtime solver target")
        invalid("words", (3, 0x7fc00000), "Invalid Runtime solver target")
        invalid("words", (0, 2), "Invalid Runtime solver target")
        invalid("owners", (0, 0), "row or owner")
        print(f"PASS solver controls live={int(mode != 'NONE' or bool(opts.provider_dir))} "
              f"moved=1 ticks=240 rejected=13 motion={digest} recording={len(original)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("client", type=Path)
    parser.add_argument("--provider-dir", type=Path)
    parser.add_argument("--author", type=Path)
    parser.add_argument("--observer", type=Path)
    parser.add_argument("--node", type=Path)
    parser.add_argument("--mode", choices=("NONE", "MODULE", "BUILTIN"), default="NONE")
    options = parser.parse_args()
    if options.author:
        if not options.observer or not options.node:
            parser.error("Authored controls require --observer and --node")
        controls(options)
    else:
        exercise(options.client, options.provider_dir)
