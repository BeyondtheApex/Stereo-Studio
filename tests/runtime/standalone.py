"""Exercise the native Runtime from a relocated directory without SDKs or Node."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from bundle import check, imports


def install(binary, folder):
    for name in imports(binary):
        check(not name.startswith(("vulkan", "physx", "sdl", "openxr", "node", "pxphysics")),
              f"{binary.name} imports {name}")
    return Path(shutil.copy2(binary, folder))


def run(host, argv, expected, status=0):
    win = os.environ["SYSTEMROOT"]
    env = dict(SYSTEMROOT=win, WINDIR=win, TEMP=str(host.parent), TMP=str(host.parent),
               PATH=os.pathsep.join([str(Path(win) / "System32"), win]))
    result = subprocess.run([host, *argv], cwd=host.parent, env=env, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=20, check=False)
    text = result.stdout.decode("utf-8", errors="replace")
    check(result.returncode == status and expected in text,
          f"Expected {expected!r}, got {result.returncode} {text}")
    return text.strip()


def admission(host, ir):
    empty = dict(format="studio-runtime", version=1, fixedHz=1, entities=[], modules=[], events=[])
    entry = dict(space="app", name="x")
    for plan in (empty, dict(empty, fixedHz=480, entities=[entry])):
        ir.write_text(json.dumps(plan), encoding="utf-8")
        run(host, ["--load", ir], "tick=1")
    column = dict(name="poses", layout="vector", stride=16, capacity=2, owners=[0], words=[0,1,2,3])
    poses = dict(empty, entities=[entry], columns=[column])
    ir.write_text(json.dumps(poses), encoding="utf-8")
    run(host, ["--load", ir], "tick=1")
    base = json.dumps(empty)
    cases = [
        ("", "length"),
        ("{", "parse_error"),
        (base+"\0{}", "zero byte"),
        (json.dumps(poses).replace('"words":', r'"wor\u0064s": [], "words":'), "Duplicate property"),
        (dict(poses, columns=[dict(column, words=[{}])]), "Unexpected Runtime object"),
        (dict(poses, columns=[dict(column, owners=[[0]])]), "Unexpected Runtime array"),
        (dict(poses, columns=[dict(column, stride=[16])]), "Unexpected Runtime array"),
        ('{"fixedH\\u007a": 120,' + base[1:], "Duplicate property"),
        (dict(empty, format="studio-renderer"), "format"),
        (dict(empty, version=2), "version"),
        (dict(empty, fixedHz=0), "fixedHz"),
        (dict(empty, fixedHz=481), "fixedHz"),
        (dict(empty, fixedHz=1.1), "fixedHz"),
        (dict(empty, fixedHz=True), "fixedHz"),
        ({k: v for k, v in empty.items() if k != "fixedHz"}, "fixedHz"),
        (dict(empty, renderTarget="primary"), "renderTarget"),
        (dict(empty, entities=[entry, entry]), "Duplicate Runtime entity"),
        (dict(empty, entities=[dict(entry, space="native")]), "Reserved"),
        (dict(empty, entities=[dict(entry, name="a/b")]), "name"),
        (dict(empty, entities=[dict(entry, device=1)]), "device"),
        (dict(empty, entities=[dict(entry, name=["x"])]), "Unexpected Runtime array"),
        (dict(poses, columns=[column, column]), "Duplicate Runtime column"),
        (dict(poses, columns=[dict(column, owners=[1])]), "owner"),
        (dict(poses, columns=[dict(column, stride=5)]), "layout"),
        (dict(poses, columns=[dict(column, words=[1])]), "layout"),
        (dict(poses, columns=[dict(column, capacity=1048576, stride=16384, words=[], owners=[])]), "storage"),
        (dict(empty, modules=["x.dll"]), "Unbound"),
        (dict(empty, modules=["../x.dll"]), "identifier"),
        (dict(empty, modules=["x"] * 257), "modules"),
        (dict(empty, events=["unknown"]), "Too many event subscriptions"),
        (dict(empty, events=["x"] * 4097), "events"),
        (dict(empty, events=["bad\0event"]), "identifier"),
    ]
    for plan, error in cases:
        ir.write_text(plan if isinstance(plan, str) else json.dumps(plan), encoding="utf-8")
        run(host, ["--load", ir], error, 1)
    print(f"PASS Runtime IR accepted=3 rejected={len(cases)}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("--modules", type=Path, nargs=4)
    parser.add_argument("--author", type=Path)
    parser.add_argument("--node", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="Runtime 独立 ") as tmp:
        folder = Path(tmp)
        host = install(args.host, folder)
        ir = folder / "runtime.ir.json"
        if not args.author:
            admission(host, ir)
            return
        repo = args.author.resolve().parents[2]
        subprocess.run([args.node, repo / "authoring/build.mjs", "--runtime", args.author,
                        "--out", ir], cwd=repo, check=True, timeout=85)
        modules = [install(module, folder) for module in args.modules]
        print(run(host, [*modules, ir], "PASS native Runtime"))


if __name__ == "__main__":
    main()
