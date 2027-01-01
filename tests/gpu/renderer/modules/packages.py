"""Move independently linked render implementations and exercise release and rejection."""
from argparse import ArgumentParser
from copy import deepcopy
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory

import deploy

HERE = Path(__file__).resolve().parent
MANIFEST = Path("passes/probe/pass.json")
RUNTIME = "STUDIO_TEST_PASS_RUNTIME"


def sha(data):
    return hashlib.sha256(data).hexdigest()


def write(path, obj, pretty=False):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(obj, indent=2 if pretty else None), encoding="utf8")


def fixtures(args, root):
    a, b, c = args.libraries
    x, y = args.helpers
    runtime = root/"vendor"
    runtime.mkdir()
    shutil.copyfile(x, runtime/x.name)

    def make(name, program=a, helper=x, *, env=None, missing=False, no_deps=False):
        file = root/name/MANIFEST
        data = program.read_bytes() if program else b"Broken native library"
        lib = dict(file="pattern.dll", sha256=sha(data))
        dep = dict(file=helper.name, sha256=sha(helper.read_bytes()))
        if env:
            dep.update(external=env)
        meta = dict(format="studio-render-pass", version=1, name="fixture.counter", abi=1,
                    entry="studioRenderPass", contract=1, configVersion=1,
                    platform="windows", architecture="x64", implementation="1.0",
                    library=lib, dependencies=[] if no_deps else [dep], requires=["VK_KHR_ray_query"],
                    views=dict(mode="single", maxBatch=1, history=True), failure="reject")
        write(file, meta, name == "pretty")
        if not missing:
            (file.parent/lib["file"]).write_bytes(data)
            if not env and not no_deps:
                shutil.copyfile(helper, file.parent/dep["file"])
        return file, meta

    make("a")
    make("b", b)
    make("c", c, y)
    make("pretty")
    file, meta = make("absent", missing=True)
    make("external", env=RUNTIME)
    make("uninstalled", env="STUDIO_MISSING_PASS_RUNTIME")
    make("no-entry", y)
    make("bad-image", None)
    make("undeclared", no_deps=True)
    make("undeclared-delay", b, no_deps=True)
    # Deliberately list an immediate importer before its externally installed
    # helper. The implementation imports a different, bundled helper.
    for name in ("chain", "chain-missing"):
        chain, data = make(name, c, y)
        shutil.copyfile(a, chain.parent/a.name)
        data["dependencies"].insert(0, dict(file=a.name, sha256=sha(a.read_bytes())))
        if name == "chain":
            data["dependencies"].append(dict(file=x.name, sha256=sha(x.read_bytes()), external=RUNTIME))
        write(chain, data)
    for name, item in (("bad-main", "pattern.dll"), ("bad-private", x.name)):
        changed, _ = make(name)
        with (changed.parent/item).open("ab") as f:
            f.write(b"changed")
    changed, collision = make("collision")
    shutil.copyfile(y, changed.parent/x.name)
    collision["dependencies"][0]["sha256"] = sha(y.read_bytes())
    write(changed, collision)
    return file, meta


def exercise(args, root):
    working, staging = root/"other working directory", root/"temporary"
    working.mkdir()
    staging.mkdir()
    env = dict(os.environ, TEMP=str(staging), TMP=str(staging), STUDIO_TEST_PASS_RUNTIME=str(root/"vendor"))
    env.pop("STUDIO_MISSING_PASS_RUNTIME", None)

    def check(cmd, valid=True):
        run = subprocess.run(cmd, cwd=working, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             encoding="utf8", errors="replace", timeout=15)
        if run.returncode != (0 if valid else 1):
            raise RuntimeError(f"{cmd!r} returned {run.returncode}\n{run.stdout}")
        return run.stdout

    _, original = fixtures(args, root)
    cases = {}
    for index, edit in enumerate([
        {}, {"requires": []}, {"views": dict(mode="batch", maxBatch=32, history=False)},
        {"views": dict(mode="independent", maxBatch=1, history=False)},
        {"abi": 2}, {"entry": "studio_module_v2"}, {"contract": 2}, {"configVersion": 3},
        {"platform": "linux"}, {"architecture": "x86"}, {"failure": "ignore"}, {"version": 2},
        {"contract": True}, {"abi": False}, {"additional": None}, {"format": "unrelated"},
        {"name": "."*65}, {"name": "bad field"}, {"implementation": ""},
        {"library.file": "../outside.dll"}, {"library.file": "NUL.dll"},
        {"library.file": "render_counter_A.dll"}, {"library.file": "other.exe"},
        {"library.sha256": "F"*64}, {"library.sha256": "a"*63}, {"library.external": RUNTIME},
        {"views.mode": "many"}, {"views.maxBatch": 2}, {"views.maxBatch": 0}, {"views.history": 0},
        {"views": dict(mode="batch", maxBatch=33, history=True)}, {"views": {}},
        {"requires": ["x", "x"]}, {"requires": [True]}, {"requires": [" "]},
        {"dependencies": [*original["dependencies"]]*2}, {"dependencies": {}},
        {"dependencies": [dict(original["dependencies"][0], external="../outside")]},
        {"dependencies": [dict(original["dependencies"][0], file="pattern.dll")]},
    ]):
        edited = deepcopy(original)
        for field, value in edit.items():
            parent, dot, key = field.partition(".")
            if dot:
                edited[parent][key] = value
            else:
                edited[field] = value
        name = f"case-{index}.json"
        write(root/name, edited)
        cases[name] = index < 4
    (root/"duplicated.json").write_text('{"a\\u0062i":1,'+json.dumps(original)[1:], encoding="utf8")
    (root/"oversized.json").write_text(json.dumps(original)+" "*65536, encoding="utf8")
    cases.update({"duplicated.json": False, "oversized.json": False, "missing.json": False,
                  "./case-0.json": False, "a/../case-0.json": False, "a\\b.json": False,
                  "absent/"+MANIFEST.as_posix(): True, "external/"+MANIFEST.as_posix(): True})
    write(root/"cases.json", cases)
    # The junction test starts in a smaller root and remains inside our
    # disposable fixture. No source or administrator privilege is required.
    nested = root/"restricted"
    nested.mkdir()
    pointer = nested/"linked"
    check([args.node, "-e", "require('fs').symlinkSync(process.argv[1],process.argv[2],'junction')",
           root/"a"/MANIFEST.parent, pointer])
    try:
        check([args.probe, nested, "linked/pass.json"], False)
        deploy.metadata(nested, {"linked/pass.json": False})
        check([args.node, HERE/"metadata.mjs", nested, "--outside"])
    finally:
        pointer.rmdir()
    deploy.metadata(root, cases)
    print(check([args.node, HERE/"metadata.mjs", root]), end="")
    for path, expect in cases.items():
        result = check([args.probe, root, path], expect)
        if expect and result.strip().split()[-1] != sha((root/path).read_bytes()):
            raise RuntimeError("Invalid native manifest receipt "+path)
    print("Matched metadata cases", len(cases), "before activation", flush=True)
    print(check([args.probe, root]), end="")
    deploy.test(args, root, MANIFEST, original, check)
    if list(staging.iterdir()) or list(working.iterdir()):
        raise RuntimeError(f"Unretired files in {staging} or {working}")


def main():
    ap = ArgumentParser(description=__doc__)
    ap.add_argument("--node", type=Path, required=True)
    ap.add_argument("--probe", type=Path, required=True)
    ap.add_argument("--libraries", type=Path, nargs=3, required=True)
    ap.add_argument("--helpers", type=Path, nargs=2, required=True)
    ap.add_argument("--out", type=Path)
    args = ap.parse_args()
    if args.out:
        args.out.mkdir(parents=True)
        exercise(args, args.out.resolve())
    else:
        with TemporaryDirectory(prefix="Renderer \u6a21\u5757 ") as tmp:
            exercise(args, Path(tmp))


if __name__ == "__main__":
    main()
