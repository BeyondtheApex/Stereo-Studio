"""TS -> Slang -> IR -> native admission -> GPU -> independent exact CPU reference.

Keep diagnostics separate from performance runs. No source, SDK, compiler,
camera, host count query, physics step or image is needed by this workload.
"""
import argparse
import copy
import hashlib
import json
import os
import re
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
TESTS = ROOT / "tests" / "compute"
SCENES = Path(os.environ.get("STUDIO_TEST_SCENES", TESTS))


def watch_frames(original, edits):
    # A headless scene without a solver can render the entire original run
    # before the 175 ms file watcher has observed every sequential edit.
    return max(original, 1024 * edits) if SCENES != TESTS else original


def require(ok, why):
    if not ok:
        raise AssertionError(why)


def run(*command, cwd=ROOT, reject=None, env=None):
    child = subprocess.run([str(x) for x in command], cwd=cwd, env=env,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           timeout=90, text=True, encoding="utf8", errors="replace")
    log = child.stdout
    if reject is None:
        require(child.returncode == 0, f"{command} exited {child.returncode}\n{log}")
    else:
        require(child.returncode == 1 and re.search(reject, log, re.I),
                f"Expected {reject!r}, got exit {child.returncode}\n{log}")
        require("compute frames=" not in log, f"Bad admission reached execution\n{log}")
    return log


def words(folder, name):
    return [n for (n,) in struct.iter_unpack("<I", (folder / (name + ".bin")).read_bytes())]


def check(folder, count, frames):
    expected = [4*i+10 if i < count else 0xcafe1234 for i in range(160)]
    expected[0] += frames
    require(words(folder, "values") == expected, f"Data or tail corruption at {count}/{frames}")
    require(words(folder, "ticks") == [frames], "Persistent counter reset or extra step")
    require(words(folder, "last") == [expected[130]], "Unexpected result at byte offset 520")


def project_modules(node, output, reference):
    """Compile a second copy as an external project, then break its contracts."""
    reflect = (node, ROOT / "authoring/compute-reflection.mjs")
    run(*reflect, "--check")
    project = output / "外部 工程"
    folder = project / "kernels"
    folder.mkdir(parents=True, exist_ok=True)
    entry = project / "buffers.ts"
    check_solver = ("import {solverInput} from 'studio'\n"
                    "if (solverInput('rigid').publication.stride !== 28) throw Error('Solver publication')\n")
    entry.write_text(check_solver+(TESTS / "buffers.ts").read_text(encoding="utf8").replace(
        "../../authoring/sdk.js", "studio"), encoding="utf8")
    for file in ["points.slang", "advance.slang", "generate.slang"]:
        shutil.copyfile(TESTS / "kernels" / file, folder / file)
    manifest = folder / "programs.json"
    manifest.write_text(json.dumps({"points": {"entry": "mapPoints"}, "advance": {}, "generate": {}}), encoding="utf8")
    generate = [*reflect, "--project-root", project, manifest]
    # No TypeScript installation required by the signature generator. Keep
    # its cache isolated for corruption tests, even during parallel builds.
    env = {**os.environ, "FRAME_WORK": str(project / "scratch")}
    run(*generate, env=env)
    require("compiled compute" not in run(*generate, "--check", env=env), "Expected a warm hit")
    cache = project / "scratch" / "authoring" / "compute"
    record = next(cache.glob("*.json"))
    canonical = record.read_bytes()
    contents = json.loads(canonical)
    contents["shape"]["threads"]["x"] = 999
    record.write_text(json.dumps(contents), encoding="utf8")
    require("compiled compute" in run(*generate, "--check", env=env) and record.read_bytes() == canonical,
            "Damaged reflection metadata reused")
    generated = output / "standalone.ir.json"
    build = [node, ROOT / "authoring/build.mjs", "--project-root", project, entry, "--out", generated]
    run(*build)
    require(generated.read_bytes() == reference, "Project-root resolution changed the compute program")
    points = folder / "points.slang"
    original = points.read_text(encoding="utf8")
    points.write_text(original.replace("numthreads(64,", "numthreads(32,"), encoding="utf8")
    run(*generate, "--check", reject="Stale Slang bindings", env=env)
    run(*build, reject="stale threads")
    require(generated.read_bytes() == reference, "Stale bindings replaced the prior program")
    run(*generate, env=env)
    run(*build)
    require(json.loads(generated.read_bytes())["compute"]["steps"][1]["threads"]["x"] == 32,
            "Regenerated workgroup size was ignored")
    # A newly added include can shadow an SDK helper without changing any
    # file in the old compiler dependency list. It must invalidate the hit.
    guard = folder / "elementGuard.slangh"
    shutil.copyfile(ROOT / "authoring/kernels/elementGuard.slangh", guard)
    try:
        run(*build, reject="stale elements")
    finally:
        guard.unlink()
    outside = output / "outside.slangh"
    shutil.copyfile(TESTS / "kernels/coefficients.slangh", outside)
    points.write_text('#include "../../outside.slangh"\n'+original, encoding="utf8")
    run(*generate, reject="dependency outside", env=env)
    points.write_text(original, encoding="utf8")
    run(*generate, env=env)
    run(*build)
    require(generated.read_bytes() == reference, "External project failed to recover")
    print("Project module reflection, dependency shadowing, cache repair and stale bindings passed")


def exercise(player, node, output):
    tool = (node, ROOT / "authoring/build.mjs")
    run(*tool, "--types-only", TESTS / "types.ts", TESTS / "buffers.ts")
    program = output / "buffers.ir.json"
    build = [*tool, "--out", program, TESTS / "buffers.ts"]
    run(*build)
    raw = program.read_bytes()
    project_modules(node, output, raw)
    sample = json.loads(raw)
    cached = run(*build)
    require("compiled compute" not in cached and program.read_bytes() == raw, "Unstable shader cache")
    run(*tool, "--verify", program)
    roots = output / ".studio" / "compute"
    record = sample["compute"]["steps"][1]
    require("code" not in record and record["entry"] == "mapPoints", "Source leaked into IR")
    for step in sample["compute"]["steps"]:
        if step["op"] == "kernel":
            key = step["module"]
            require(hashlib.sha256((roots/(key+".spv")).read_bytes()).hexdigest() == key, "Module digest")

    # Run without a JS engine or SDK commands on PATH. The Vulkan loader
    # remains in System32 and the application DLLs are next to the player.
    env = os.environ.copy()
    if "SystemRoot" in env:
        env["PATH"] = str(Path(env["SystemRoot"]) / "System32")
    env.pop("VULKAN_SDK", None)
    def play(*args, file=program, reject=None):
        return run(player, "--headless", "--program", file, *args, cwd=output, env=env, reject=reject)
    dest = output / "values"
    log = play("--readback", dest, "--frames", "9", "--validate", "--profile",
               "--metrics", output / "metrics.csv")
    check(dest, 131, 9)
    for token in ["Vulkan errors=0 warnings=0", "compute frames=9 slots=3 submissions=9",
                  "upload_bytes=2100 ", "readback_bytes=648 ", "copy_bytes=5760 "]:
        require(token in log, log)
    require("physics steps=" not in log and "rendered=" not in log, log)
    regular = play("--frames", "12")
    # First upload, then initialized persistent inputs. Reusing a retired
    # transient slot keeps the second plan and its six barriers per frame.
    require(re.search(r"readback_bytes=0\b", regular) and
            "submissions=12 tasks=50 barriers=72 compilations=2 cache_hits=10 " in regular, regular)
    variant = output / "variant.ir.json"
    def write(data):
        variant.write_text(json.dumps(data), encoding="utf8")
    for n in [0, 1, 63, 64, 65, 128, 130]:
        data = copy.deepcopy(sample)
        data["compute"]["steps"][1]["grid"]["count"] = n
        write(data)
        play("--readback", dest, "--frames", "5", file=variant)
        check(dest, n, 5)

    # Adding a redundant explicit prerequisite must not reorder a later
    # implicit copy ahead of the producer. A forward edge must also work.
    for forward in (False, True):
        ordered = copy.deepcopy(sample)
        steps = ordered["compute"]["steps"]
        steps[1]["after"] = ["clear"]
        if forward:
            steps[0], steps[1] = steps[1], steps[0]
        write(ordered)
        play("--readback", dest, "--frames", 5, "--validate", file=variant)
        check(dest, 131, 5)

    # Assert a specific rejection reason to distinguish negative controls
    # from missing packages, driver failures and process crashes.
    reasons = []
    def invalid(pattern, change):
        data = copy.deepcopy(sample)
        plan = data["compute"]
        change(plan, plan["buffers"], plan["steps"], plan["steps"][1])
        write(data)
        play("--readback", dest, file=variant, reject=pattern)
        reasons.append(pattern)
    invalid("version", lambda p,b,s,k: p.update(version=7))
    invalid("unexpected|unknown", lambda p,b,s,k: b[0].update(typo=3))
    invalid("offset", lambda p,b,s,k: b[0]["fields"][1].update(offset=12))
    invalid("stride", lambda p,b,s,k: b[0].update(stride=12))
    invalid("overflow", lambda p,b,s,k: b[1].update(capacity=2**31))
    invalid("length|capacity", lambda p,b,s,k: b[0].update(length=200))
    invalid("capacity", lambda p,b,s,k: k["grid"].update(count=161))
    invalid("range", lambda p,b,s,k: k["ports"][0]["region"].update(bytes=2128))
    invalid("range|unaligned", lambda p,b,s,k: k["ports"][0]["region"].update(offset=2))
    invalid("Unknown reference", lambda p,b,s,k: s[0]["target"].update(resource="absent"))
    invalid("duplicate", lambda p,b,s,k: b[1].update(name="points"))
    invalid("duplicate", lambda p,b,s,k: s[0].update(name="transform"))
    invalid("cycle", lambda p,b,s,k: (s[0].update(after=["transform"]), k.update(after=["clear"])))
    invalid("before initialization", lambda p,b,s,k: s.pop(0))
    invalid("before initialization", lambda p,b,s,k: (s.pop(0), k["grid"].update(count=0)))
    invalid("binding count", lambda p,b,s,k: k["ports"].pop())
    invalid("binding name", lambda p,b,s,k: k["ports"][0].update(name="wrong"))
    invalid("workgroup", lambda p,b,s,k: k["threads"].update(x=32))
    invalid("access mismatch", lambda p,b,s,k: k["ports"][1].update(access="read"))
    invalid("field scalar", lambda p,b,s,k: b[0]["fields"][0].update(scalar="int"))
    invalid("field name", lambda p,b,s,k: b[0]["fields"][1].update(name="other"))
    invalid("entry", lambda p,b,s,k: k.update(entry="wrong"))
    invalid("push constant", lambda p,b,s,k: k.update(params=[1,2]))
    invalid("module digest", lambda p,b,s,k: k.update(module="../"+"a"*61))
    invalid("literal|invalid|params|out of range", lambda p,b,s,k: k.update(params=[2**32]))
    invalid("copy lengths", lambda p,b,s,k: s[2]["source"].update(bytes=512))
    invalid("overlapping", lambda p,b,s,k: s[2]["target"].update(resource="work"))
    invalid("readback filenames", lambda p,b,s,k: p["readbacks"][0].update(name="Last"))
    invalid("invalid compute identifier", lambda p,b,s,k: p["readbacks"][0].update(name="../escape"))
    module = roots / (record["module"]+".spv")
    damaged = bytearray(module.read_bytes())
    damaged[-1] ^= 1
    module.write_bytes(damaged)
    play(reject="Damaged shader module")
    run(*tool, "--verify", program, reject="damaged compute module")
    run(*build)
    require(program.read_bytes() == raw, "IR changed during cache repair")
    play("--readback", dest)
    check(dest, 131, 1)
    # The generated command advances 1,2,3,4,0,1... over successive frames.
    # Zero and out-of-contract counts leave the entire destination untouched.
    indirect_program = output / "indirect.ir.json"
    run(*tool, "--out", indirect_program, TESTS / "indirect.ts")
    spec = json.loads(indirect_program.read_bytes())
    for frames in range(1, 8):
        n = frames % 5
        bounded = n if n <= 3 else 0
        expected = [19*i+71 if i < bounded*64 else 0xcdcdcdcd for i in range(192)]
        report = play("--readback", dest, "--frames", frames, "--validate", file=indirect_program)
        require("Vulkan errors=0 warnings=0" in report and re.search(r"readback_bytes=772\b", report), report)
        require(words(dest, "status") == [int(n > 3)], f"Overflow not reported on frame {frames}")
        require(words(dest, "values") == expected, f"Wrong indirect payload on frame {frames}")
        direct = copy.deepcopy(spec)
        compute = direct["compute"]
        compute["steps"][-1]["grid"] = {"mode":"groups", "groups":{"x":bounded, "y":1, "z":1}}
        compute["readbacks"].pop()
        compute["buffers"].pop(2)
        write(direct)
        play("--readback", dest, "--frames", frames, file=variant)
        require(words(dest, "values") == expected, f"Wrong direct payload on frame {frames}")
    require("readback_bytes=0 " in play("--frames", "100", "--profile", file=indirect_program), "Counter readback")
    sample = spec
    invalid("before initialization", lambda p,b,s,k: s.pop(0))
    invalid("checked", lambda p,b,s,k: s[-1]["grid"].update(checked="arguments"))
    invalid("unaligned|range", lambda p,b,s,k: s[-1]["grid"]["args"].update(offset=2))
    invalid("ceiling|positive|limit", lambda p,b,s,k: s[-1]["grid"]["maxGroups"].update(x=0))
    # A single TS program switches algorithm and resource size. A compiler
    # failure must not publish the new document or destroy the old binary.
    module_file = output / "explicit-input.slang"
    module_source = (TESTS / "kernels/asset.slang").read_text(encoding="utf8")
    module_file.write_text(module_source, encoding="utf8")
    coefficients = output / "coefficients.slangh"
    constants = (TESTS / "kernels/coefficients.slangh").read_text(encoding="utf8")
    size_file = output / "size.txt"
    generated = output / "replace.ir.json"
    compile_asset = [*tool, "--out", generated, TESTS / "asset.ts",
                     "--asset", "kernel="+str(module_file), "--asset", "capacity="+str(size_file)]
    previous = None
    for size, a, b in [(97,5,71), (513,5,71), (513,7,2)]:
        coefficients.write_text(constants.replace("5u", f"{a}u").replace("71u", f"{b}u"), encoding="utf8")
        size_file.write_text(str(size), encoding="utf8")
        run(*compile_asset)
        blob = generated.read_bytes()
        digest = json.loads(blob)["compute"]["steps"][0]["module"]
        if previous:
            require((digest == previous) == (a == 5), "Code and capacity conflated in shader key")
        previous = digest
        play("--readback", dest, file=generated)
        require(words(dest,"values") == [i*a+b for i in range(size)], "Algorithm replacement")
    for source, reason in [
        (module_source.replace("dst[id.x] =", "dst[id.x] = ;"), r"explicit-input\.slang[:(]\d+"),
        (module_source.replace("dst", "other"), r"missing other"),
        (module_source.replace("RWStructuredBuffer<uint>", "RWStructuredBuffer<float>"), r"element type mismatch"),
        (module_source.replace('#include "elementGuard.slangh"', ""), r"elements.*elementGuard"),
    ]:
        module_file.write_text(source, encoding="utf8")
        log = run(*compile_asset, reject=reason)
        require("procedural" in log and "buildArray" in log, "Missing shader node/entry diagnostic")
        require(generated.read_bytes() == blob, "Rejected module overwrote prior program")
    play("--readback", dest, file=generated)
    require(words(dest,"values") == [i*7+2 for i in range(513)], "Old shader lost after rejected replacement")
    module_file.write_text(module_source, encoding="utf8")
    run(*compile_asset)
    require(generated.read_bytes() == blob, "Restored source changed kernel")
    print("Public compute exact results, zero and tails, cache repair,", len(reasons), "admission failures")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--player", type=Path, required=True)
    parser.add_argument("--node", default=shutil.which("node"))
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if args.output:
        args.output.mkdir(parents=True, exist_ok=True)
        exercise(args.player.resolve(), args.node, args.output.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="compute-") as folder:
            exercise(args.player.resolve(), args.node, Path(folder))


if __name__ == "__main__":
    main()
