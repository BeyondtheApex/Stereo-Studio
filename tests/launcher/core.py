"""Exercise world, modules, GPU and capture with the physical host absent."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT/name) for name in ("tools","tests/bundle")]
from bundle import SOLVER, imports, check, sha
from relocate import isolated_environment


def exercise(args, folder):
    kit = folder/"core"
    kit.mkdir(parents=True)
    peers = [args.native, args.runtime, args.observer]
    if args.provider != "NONE":
        peers.extend(args.native.parent.glob("PhysX*.dll"))
    if args.provider == 'MODULE':
        # This world requires simulation. The provider is resolved at runtime
        # and therefore absent from the static import table of the consumer.
        provider = args.native.parent/SOLVER
        check(provider.is_file(), f'Missing configured solver module {provider}')
        peers.append(provider)
    deps = {}
    for src in peers:
        target = kit/src.name
        shutil.copyfile(src, target)
        deps[target.name] = imports(target)
        check(not any(dep.startswith(("sdl", "openxr")) for dep in deps[target.name]),
              f"Interactive dependency on the core path {target.name}")
    for item in ("assets", "shaders", "spv", "authoring"):
        shutil.copytree(args.native.parent/item, kit/item)
    program = kit/"consumer.ir.json"
    shutil.copyfile(args.program, program)
    env = isolated_environment()
    # Independent validation layer discovery, without adding an SDK directory
    # to this executable's DLL search path.
    if os.environ.get("VK_ADD_LAYER_PATH"):
        env["VK_ADD_LAYER_PATH"] = os.environ["VK_ADD_LAYER_PATH"]
    env["VK_LAYER_VALIDATE_SYNC"] = "1"

    def run(label, command, expected, refused=False):
        task = subprocess.run(command, cwd=kit, env=env, timeout=65, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT)
        out = folder/(label+".log")
        out.write_bytes(task.stdout)
        text = task.stdout.decode("utf8", errors="replace")
        check(bool(task.returncode) == refused and expected in text,
              f"{label} failed ({task.returncode})\n{text[-1100:]}")
        print(text[text.index(expected):].splitlines()[0])

    run("native", [kit/args.runtime.name, kit/args.observer.name], "closed contexts=")
    excluded = args.provider == "NONE"
    run("display", [kit/args.native.name, kit, program, folder/"capture", "shared", "4"],
        "STUDIO_PHYSICS_PROVIDER=NONE" if excluded else "PASS consumers peer=0 workers=4 actors=1 displays=84",
        refused=excluded)
    proof = {"provider":args.provider, "imports":deps, "files":{src.name:sha(kit/src.name) for src in peers},
             "program":sha(program), "native":sha(folder/"native.log"),"display":sha(folder/"display.log")}
    (folder/"verified.json").write_text(json.dumps(proof, indent=2), encoding="utf8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for key in ("native", "runtime", "observer", "program"):
        parser.add_argument("--"+key, type=lambda p: Path(p).resolve(strict=True), required=True)
    parser.add_argument("--provider", choices=("MODULE", "BUILTIN", "NONE"), default="MODULE")
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    if args.out:
        args.out.mkdir(parents=True)
        exercise(args, args.out.resolve())
    else:
        with tempfile.TemporaryDirectory() as temp:
            exercise(args, Path(temp))
