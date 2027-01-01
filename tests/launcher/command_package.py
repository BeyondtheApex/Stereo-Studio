"""Project, caller and receipt all own different paths during an indexed replay."""
import argparse
import json
import os
from pathlib import Path
import shutil
import tempfile
import uuid

from check import HERE, ROOT, invoke, isolated_environment, require
from bundle import sha
from launcher.freeze import ENTRY, INVENTORY, RECEIPT, freeze, verify

DIGEST = "commandReplaySha256"
FLAG = "--command-replay"
MEMBER = "authoring/commands.json"


def refused(operation, reason):
    try:
        operation()
    except (OSError, ValueError) as error:
        require(reason in str(error), str(error))
        return
    raise AssertionError("Invalid package accepted: "+reason)


def witness(folder, log, mode):
    require("command_tape mode="+mode in log and "Vulkan errors=0 warnings=0" in log and
            "physics=inactive" in log, log[-1500:])
    layers = {p.relative_to(folder).as_posix():sha(p) for p in sorted(folder.rglob("*.png"))}
    require(len(layers) == 16, layers)
    return layers, [sha(folder/file) for file in ("views.csv", "actors.csv", "events.jsonl")]


def launch_file(folder):
    return json.loads((folder/RECEIPT).read_bytes())


def admission(args, project, record, cwd):
    """Each preflight queries the selected library once and opens no world."""
    probe = project/"probe.dll"
    shutil.copyfile(args.probe, probe)
    request = launch_file(record)
    request["modules"] = [dict(file=probe.name, sha256=sha(probe))]
    path = record/"probe.json"
    env = dict(os.environ, STUDIO_TEST_INPUT=str(probe), STUDIO_TEST_OBSERVER="", STUDIO_TEST_CHECK_ONLY="1")

    def checked(output):
        require(output.count("queried_once") == 1 and "unexpected_activation" not in output and
                "device=" not in output and "Vulkan errors=" not in output, output)

    for tape in (True, False):
        options = ["--ipc", "cold-"+uuid.uuid4().hex, "--command-log", str(cwd/"tape.json")] if tape else []
        if not tape:
            del request["options"]["--command-log"]
        path.write_text(json.dumps(request), encoding="utf8")
        checked(invoke(args.host, "--check", path, cwd=cwd))
        checked(invoke(args.driver, "--headless", "--program", project/"base.ir.json",
                       "--frames", "8", *options, cwd=cwd, env=env))
    require(not (cwd/"tape.json").exists() and not (record/"commands.json").exists(),
            "Preflight recorded a command")
    env["STUDIO_TEST_OBSERVER"] = str(project/"missing.dll")
    refused = invoke(args.driver, "--headless", "--program", project/"base.ir.json",
                     "--frames", "8", cwd=cwd, code=1, reason="Expected absolute native module path", env=env)
    checked(refused)
    print("Verified single library admission in both hosts with and without a command journal")


def exercise(root, args):
    host = args.host.resolve(strict=True)
    old, cwd = root/"original", root/"unrelated"
    project, caller = old/"项目", old/"caller"
    for folder in (project, caller, cwd):
        folder.mkdir(parents=True)
    invoke(args.node, ROOT/"authoring/build.mjs", HERE/"inside-none.ts", "--project-root", HERE,
           "--out", project/"base.ir.json", cwd=caller)
    shutil.copyfile(HERE/"command.ts", project/"project.ts")

    def prepare(dest, *overrides, **kwargs):
        return invoke(args.node, ROOT/"tools/launcher/launch.mjs", project/"project.ts",
                      "--bin", host.parent, "--out", dest, "--prepare", *overrides, cwd=caller, **kwargs)

    record, declared, overridden = old/"record", old/"project", old/"operator"
    prepare(record, "--unset", FLAG, "--set", "--ipc=tape-"+uuid.uuid4().hex, "--set", "--command-log=commands.json")
    require(DIGEST not in launch_file(record), "A disabled command input was hashed")
    if args.probe:
        admission(args, project, record, cwd)
    expected = witness(record, invoke(host, record/RECEIPT, cwd=cwd), "record")
    journal = (record/"commands.json").read_bytes()
    local, other = project/"commands.json", caller/"commands.json"
    require(not local.exists() and not other.exists() and len(json.loads(journal)["frames"]) == 8,
            "Recording did not stay beside its receipt")
    prepare(old/"missing", code=2, reason="ENOENT")
    require(not (old/"missing").exists(), "Failed prepare published a receipt")
    local.write_bytes(journal)
    other.write_bytes(journal+b"\n")
    script = project/"project.ts"
    authoring = script.read_text(encoding="utf8")
    script.write_text(authoring.replace("'commands.json'", "'../caller/commands.json'"), encoding="utf8")
    prepare(old/"escaped", code=2, reason="project-relative")
    script.write_text(authoring, encoding="utf8")
    prepare(declared)
    prepare(overridden, "--set", FLAG+"=commands.json")
    first, second = launch_file(declared), launch_file(overridden)
    require(first["options"][FLAG] == {"project":"commands.json"} and first[DIGEST] == sha(local), first)
    selection = second["options"][FLAG]
    chosen = Path(selection["cli"])
    require(selection["project"] == "commands.json" and chosen.is_absolute() and chosen.samefile(other) and
            second[DIGEST] == sha(other) != first[DIGEST], second)
    options = dict(binary=host.parent, work=Path(os.environ["FRAME_WORK"]), sdk=Path(os.environ["VULKAN_SDK"]))

    bad = declared/"bad.json"

    def candidate(request, reason=None):
        bad.write_text(json.dumps(request), encoding="utf8")
        invoke(host, "--check", bad, cwd=cwd, code=1 if reason else 0, reason=reason)

    candidate(first | {DIGEST:"z"*64}, "Invalid command tape digest")
    candidate(first | {DIGEST:"0"*64}, "Command tape digest mismatch")
    candidate(first | {"options":first["options"] | {FLAG:{"cli":False}}}, "Unused command tape digest")
    for name in ("../caller/commands.json", str(other), "C:commands.json"):
        candidate(first | {"options":first["options"] | {FLAG:{"project":name}}}, "project-relative")
    candidate(first | {"options":first["options"] | {FLAG:{"cli":"commands.json"}}}, "absolute CLI")
    candidate(first | {"options":first["options"] | {"--metrics":{"cli":str(local)}}}, "Diagnostic paths")
    # An older relative request used the receipt directory, even for a project value.
    legacy = dict(first)
    del legacy[DIGEST]
    legacy_file = declared/"commands.json"
    legacy_file.write_bytes(journal+b"\n\n")
    local.rename(project/"withheld")
    candidate(legacy)
    invoke(host, "--check", declared/RECEIPT, cwd=cwd, code=1, reason="Launch host failed")
    (project/"withheld").rename(local)
    # A substituted but still parseable file fails before a device or output is opened.
    local.write_bytes(other.read_bytes())
    invoke(host, declared/RECEIPT, cwd=cwd, code=1, reason="Command tape digest mismatch")
    refused(lambda: freeze(declared/RECEIPT, root/"failed", **options), "Command tape digest mismatch")
    require(not (root/"failed").exists() and not (declared/"frame.csv").exists(), "Partial output")
    local.write_bytes(journal)

    env = isolated_environment()
    for key in ("VK_ADD_LAYER_PATH", "VK_LAYER_VALIDATE_SYNC"):
        if key in os.environ:
            env[key] = os.environ[key]
    cases = (("project", "project", declared/RECEIPT, first[DIGEST]),
             ("operator", "cli", overridden/RECEIPT, second[DIGEST]),
             ("legacy", "project", bad, sha(legacy_file)))
    for label, origin, prepared, digest in cases:
        with tempfile.TemporaryDirectory(dir=root) as temp:
            stage = Path(temp)/"stage"
            inventory = freeze(prepared, stage, **options)
            moved = stage.rename(Path(temp)/"发布 移位")
            retired = old.rename(root/"retired")
            require(verify(moved) == inventory and inventory["files"][MEMBER]["sha256"] == digest,
                    "Wrong command tape in package")
            data = launch_file(moved)
            require(data["options"][FLAG][origin] == MEMBER and data[DIGEST] == digest, data)
            exe, receipt, source = moved/ENTRY, moved/RECEIPT, moved/MEMBER
            invoke(exe, "--check", receipt, cwd=cwd, env=env)
            backup = source.rename(root/"withheld")
            refused(lambda: verify(moved), "missing launch package")
            invoke(exe, "--check", receipt, cwd=cwd, env=env, code=1, reason="Launch host failed")
            backup.rename(source)
            raw = source.read_bytes()
            source.write_bytes(raw+b" ")
            refused(lambda: verify(moved), "digest mismatch")
            invoke(exe, receipt, cwd=cwd, env=env, code=1, reason="Command tape digest mismatch")
            source.write_bytes(raw)
            original = receipt.read_bytes()
            receipt.write_text(json.dumps({k:v for k, v in data.items() if k != DIGEST}), encoding="utf8")
            invoke(exe, "--check", receipt, cwd=cwd, env=env, code=1, reason="Missing frozen command tape digest")
            data["options"][FLAG][origin] = "../commands.json"
            receipt.write_text(json.dumps(data), encoding="utf8")
            invoke(exe, "--check", receipt, cwd=cwd, env=env, code=1, reason="project-relative")
            # Recompute the outer hash to exercise the inner path and digest checks independently.
            contents = (moved/INVENTORY).read_bytes()
            changed = json.loads(contents)
            changed["files"][RECEIPT] = {"bytes":receipt.stat().st_size, "sha256":sha(receipt)}
            (moved/INVENTORY).write_text(json.dumps(changed), encoding="utf8")
            refused(lambda: verify(moved), "Unsafe Windows path" if origin == "project" else "Invalid frozen command tape")
            data["options"][FLAG][origin] = MEMBER
            data[DIGEST] = "0"*64
            receipt.write_text(json.dumps(data), encoding="utf8")
            changed["files"][RECEIPT] = {"bytes":receipt.stat().st_size, "sha256":sha(receipt)}
            (moved/INVENTORY).write_text(json.dumps(changed), encoding="utf8")
            refused(lambda: verify(moved), "Invalid frozen command tape")
            (moved/INVENTORY).write_bytes(contents)
            receipt.write_bytes(original)
            require(verify(moved) == inventory, "Restored inventory changed")
            actual = witness(moved, invoke(exe, receipt, cwd=cwd, env=env), "replay")
            require(actual == expected and not list(cwd.iterdir()), "Relocated outputs or playback diverged")
            retired.rename(old)
            print("Replayed", label, digest, "8 frames, 16 layers, actor/view/event outputs match")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--node", required=True)
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("--probe", type=Path)
    parser.add_argument("--driver", type=Path)
    with tempfile.TemporaryDirectory(prefix="command-package-") as temp:
        exercise(Path(temp), parser.parse_args())
