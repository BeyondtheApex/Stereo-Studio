"""Offline closure tests. The minimal graphs isolate packaging from native graph admission."""
from copy import deepcopy
import json
from pathlib import Path
import shutil
import sys

TOOLS = Path(__file__).resolve().parents[4]/"tools"
sys.path.insert(0, str(TOOLS))
import renderer_packages as delivery
from bundle import sha


def expect_error(call, reason):
    try:
        call()
    except (ValueError, OSError, TypeError, KeyError) as error:
        if reason and reason not in str(error):
            raise RuntimeError(f"Expected {reason} in {error}") from error
        return
    raise RuntimeError(f"Expected rejection: {reason}")


def metadata(root, cases):
    for file, ok in cases.items():
        def describe():
            name = delivery.manifest_path(file)
            data = delivery.document(delivery.local(root, name), 65536)
            return delivery.validate(data, 1, 1)
        if ok:
            describe()
        else:
            expect_error(describe, "")


def program(metadata, path):
    ext = {k: metadata[k] for k in ("name", "contract", "configVersion", "views")}
    ext["manifest"] = path
    graph = dict(format="studio-renderer", version=2,
                 steps=[dict(name="read", op="external", extension=ext)])
    return dict(format="studio-render-session", version=2,
                pipelines=[dict(name="one", graph=graph), dict(name="two", graph=deepcopy(graph))])


def test(args, root, manifest, original, run):
    first = root/"a"
    sample = program(original, manifest.as_posix())
    notice = root/"notice.txt"
    notice.write_text("Internal loader test fixture only.\n", encoding="utf8")
    independent = root/"tools"
    independent.mkdir()
    for name in ("renderer_packages.py", "bundle.py"):
        shutil.copyfile(TOOLS/name, independent/name)
    script = independent/"renderer_packages.py"

    def write(where, data):
        where.write_text(json.dumps(data), encoding="utf8")

    def reject(name, scene, why):
        path = root/name/"scene.ir.json"
        write(path, scene)
        dest = root/"must-not-publish"
        expect_error(lambda: delivery.freeze(path, dest), why)
        if dest.exists() or list(root.glob("renderer-package-*")):
            raise RuntimeError("Published rejected package or retained its staging directory")

    reject("absent", sample, "pattern.dll")
    reject("a", dict(sample, version=1), "Unsupported renderer program version")
    legacy = deepcopy(sample)
    legacy["pipelines"][1]["graph"]["version"] = 1
    reject("a", legacy, "Unsupported renderer graph version")
    reject("bad-main", sample, "digest mismatch")
    reject("bad-private", sample, "digest mismatch")
    reject("undeclared", sample, "Undeclared DLL")
    reject("undeclared-delay", sample, "Undeclared DLL")
    reject("chain-missing", sample, "Undeclared DLL")
    reject("bad-image", sample, "Invalid DLL")
    changed = deepcopy(sample)
    changed["pipelines"][1]["graph"]["steps"][0]["extension"]["views"]["history"] = False
    reject("a", changed, "two/read")
    # No enumeration of neighboring packages, including a broken declaration.
    (first/"passes"/"unused.json").write_text("not valid JSON")
    (first/"unselected.dll").write_bytes(b"unselected")
    write(first/"source.ir.json", sample)
    target = root/"release"
    run([sys.executable, "-B", script, first/"source.ir.json", "--out", target, "--notice", notice])
    moved = root/"moved"
    first.rename(root/"source-retired")
    target.rename(moved)
    check = [sys.executable, "-B", script, "--verify", moved]
    print(run(check), end="")
    info = delivery.verify(moved)
    if len(info["files"]) != 5 or len(info["passes"]) != 1 or "licenses/notice.txt" not in info["files"]:
        raise RuntimeError("Unexpected pass inventory, binaries not deduplicated or notice missing")
    run([args.probe, moved, "--value", "41"])
    payload = moved/manifest.parent/"render_counter_a.dll"
    payload.rename(moved/"moved.dll")
    expect_error(lambda: delivery.verify(moved), "missing renderer package")
    (moved/"moved.dll").rename(payload)
    old = payload.read_bytes()
    payload.write_bytes(old+b"changed")
    expect_error(lambda: delivery.verify(moved), "digest mismatch")
    # Even an updated outer file list must be checked against the pinned pass.
    modified = deepcopy(info)
    row = modified["files"][payload.relative_to(moved).as_posix()]
    row.update(sha256=sha(payload), bytes=payload.stat().st_size)
    write(moved/delivery.INVENTORY, modified)
    expect_error(lambda: delivery.verify(moved), "Render pass digest mismatch")
    payload.write_bytes(old)
    write(moved/delivery.INVENTORY, info)
    run(check)
    chain = root/"chain"
    write(chain/"source.ir.json", sample)
    chain_target = root/"chain-release"
    delivery.freeze(chain/"source.ir.json", chain_target)
    run([args.probe, chain_target, "--value", "83"])
    external = root/"external"
    single = sample["pipelines"][0]["graph"]
    write(external/"source.ir.json", single)
    chosen = root/"external-release"
    info = delivery.freeze(external/"source.ir.json", chosen)
    if any(name.endswith("render_counter_a.dll") for name in info["files"]):
        raise RuntimeError("Unexpected redistribution of an externally installed DLL")
    run([args.probe, chosen, "--value", "41"])
    stale = chosen/manifest.parent/"render_counter_a.dll"
    shutil.copyfile(args.helpers[0], stale)
    expect_error(lambda: delivery.verify(chosen), "Unexpected or missing")
    print("PASS offline closure, atomic rejection, moved session, pinned private and external dependencies")
