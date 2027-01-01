"""Move trusted compute and stereo packages away from all shader sources."""
import argparse
import json
import hashlib
import os
from pathlib import Path
import shutil
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT/"tools"))
sys.path.insert(0, str(ROOT/"tests/compute"))
sys.path.insert(0, str(ROOT/"tools/performance"))
import bundle
import workloads
from playback import TESTS, run, require, words
from players import witness
from relocate import isolated_environment


def stereo(player, folder, key, cwd, env, program=None):
    folder.mkdir()
    flags = [] if key == "ease" else ["--fps", 90, "--rate", 120]
    if key == "scene":
        flags.append("--interpolate-physics")
    if program:
        flags.extend(["--program", program, "--validate"])
    elif key == "ease":
        flags.extend(["--save-program", folder/"saved.ir.json"])
    log = run(player, "--headless", "--frames", 11, *flags,
              "--size", "768x432", "--shadow", 256, "--no-capture",
              "--metrics", folder/"frame.csv", "--actors", folder/"actors.csv",
              "--views", folder/"views.csv", "--events", folder/"events.jsonl",
              "--sequence", folder/"eyes", cwd=cwd, env=env)
    (folder/"output.log").write_text(log, encoding="utf8")
    require("Vulkan errors=0 warnings=0" in log and "dropped_events=0" in log and
            "extent=768x432x2 shadow=256 rate=120" in log, log)
    if key == "ease":
        require("physicsHz=120 physicsHz_source=program" in log and
                "displayHz=90 displayHz_source=program" in log, "Program clock was not applied")
    return witness(folder, {"roles": 1}, 11, "768x432")


def check_sampling_files(package, folder, clean, env):
    # Saving out of a relocated player must republish all three compute
    # modules, even after the original author's cache was moved away.
    scene = bundle.program((package/bundle.PROGRAM).read_bytes())
    saved = bundle.program((folder/"saved.ir.json").read_bytes())
    require(scene == saved, "Saving changed the runtime or sampling plan")
    modules = bundle.compute_modules(scene)
    files = {"authoring/" + p.relative_to(folder).as_posix(): bundle.sha(p)
             for p in (folder/".studio"/"compute").glob("*")}
    require(modules == files, "Missing, extra or changed modules in saved program")

    # The packaged IR is the only input. A missing or damaged custom kernel
    # must not quietly select the embedded command-line preset.
    key = scene["presentation"]["transform"]["module"]
    module = (package/bundle.PROGRAM).parent/".studio"/"compute"/(key+".spv")
    code = module.read_bytes()
    args = [package/bundle.APP, "--headless", "--frames", 1, "--no-capture"]
    try:
        module.write_bytes(code[:-1]+bytes([code[-1]^1]))
        for label, reason in (("damaged", "Damaged shader module"), ("missing", "presentation|file_size|[.]spv")):
            if label == "missing":
                module.unlink()
            log = run(*args, cwd=clean, env=env, reject=reason)
            require("start extent=" not in log, "Invalid presentation kernel reached playback")
            (folder/(label+".log")).write_text(log, encoding="utf8")
    finally:
        module.write_bytes(code)


def exercise(node, binary, work, output, *, without_solver=False):
    cold = output/"private"
    cold.mkdir()
    clean = output/"empty-directory"
    clean.mkdir()
    results = output/"logs"
    results.mkdir()
    sdk = bundle.sdk_for(binary)
    packages = {}
    references = {}
    validation = dict(os.environ, VK_ADD_LAYER_PATH=str(sdk/"Bin"), VK_LAYER_VALIDATE_SYNC="1")
    for key, source in (("standalone", TESTS/"indirect.ts"), ("scene", TESTS/"physical.ts"),
                        ("packed", TESTS/"packed.ts"), ("ease", ROOT/"tests/bundle/sampling.ts"),
                        ("off", TESTS/"presentation.ts")):
        path = cold/(key+".ir.json")
        args = []
        if key in ("scene", "ease", "off"):
            settings = cold/"settings.json"
            settings.write_text(json.dumps(dict(rows=65, capacity=65, sample="presented", mode=key)), encoding="utf8")
            args = ["--asset", "settings="+str(settings)]
        run(node, ROOT/"authoring/build.mjs", source, "--out", path, *args)
        doc = json.loads(path.read_bytes())
        modules = bundle.compute_modules(doc)
        blocks = bundle.compute_blocks(doc)
        require(len(modules)=={"packed": 1, "ease": 3}.get(key, 2), "Unexpected compute kernel count")
        if key == "ease":
            transform = doc["presentation"]["transform"]
            require(transform["module"] in modules.values() and transform["params"] == [2],
                    "Missing presentation kernel or constants")
        if key == "off":
            require(doc["presentation"] == {}, "Missing explicit bypass")
        require(len(blocks)==int(key=="packed"), "Unexpected data file count")
        expected = modules | {name:digest for name,(digest,_) in blocks.items()}
        assets = workloads.shader_files(path, doc, {})
        require({("authoring/"+k.as_posix()):workloads.sha(v) for k,v in assets.items()} == expected,
                "Workload freezer and standalone player use different modules")
        sample = (cold/".studio"/"compute"/(doc["presentation"]["transform"]["module"]+".spv") if key == "ease" else
                  next(v for k,v in assets.items() if k.suffix==".spv"))
        original = sample.read_bytes()
        try:
            sample.write_bytes(original[:-1]+bytes([original[-1]^1]))
            try:
                workloads.shader_files(path, doc, {})
            except ValueError as exc:
                require("corrupt compute module" in str(exc), exc)
            else:
                raise AssertionError("Accepted a changed compute module")
        finally:
            sample.write_bytes(original)
        dest = output/("package-"+key)
        target = dest.with_suffix(".zip") if key == "ease" else dest
        if without_solver and key in ("scene", "ease", "off"):
            try:
                bundle.build(target, path, binary, work, sdk)
            except ValueError as exc:
                require("Missing required solver provider" in str(exc) and not target.exists(), exc)
                continue
            raise AssertionError(f"Excluded build packaged a physical program: {key}")
        metadata = bundle.build(target, path, binary, work, sdk)
        if target != dest:
            verifier = output/"verify.py"
            shutil.copyfile(ROOT/"tools/bundle.py", verifier)
            run(sys.executable, "-I", "-B", verifier, "--verify", target, cwd=clean)
            # Extract only our own archive after successful standalone verification.
            with zipfile.ZipFile(target) as archive:
                archive.extractall(dest)
        require(bundle.verify(dest)==metadata, "Invalid package")
        require(all(metadata["files"][p]["sha256"]==h for p, h in expected.items()), "Missing module or word file")
        if bundle.compute_only(doc):
            require(not metadata["assets"]["files"] and not (dest/"spv").exists(),
                    "Compute-only package contains scene resources")
        else:
            references[key] = stereo(binary/bundle.APP, results/(key+"-source"), key, ROOT, validation, path)
        for member,(digest,size) in blocks.items():
            raw = (dest/member).read_bytes()
            require(len(raw)==size and hashlib.sha256(raw).hexdigest()==digest,"Invalid payload")
        packages[key] = dest
    # Move the entire shared source cache aside before launching each copy
    # from an empty directory with only OS DLL search paths.
    cold.rename(output/"unavailable")
    env = isolated_environment()
    for key, package in packages.items():
        if key in references:
            actual = stereo(package/bundle.APP, results/(key+"-moved"), key, clean, env)
            for field, value in references[key].items():
                require(actual[field] == value, f"{key} changed {field} during relocation")
            if key == "ease":
                check_sampling_files(package, results/(key+"-moved"), clean, env)
        else:
            output_name = "words" if key == "standalone" else "packed"
            log = run(package/bundle.APP, "--headless", "--readback", results/output_name,
                      "--frames", 3, cwd=clean, env=env)
            (results/(key+".log")).write_text(log, encoding="utf8")
            require("Vulkan errors=0 warnings=0" in log, log)
        require(not list(clean.iterdir()), "Player unexpectedly created local resources")
        bundle.verify(package)
    require(words(results/"words", "values")==[19*i+71 for i in range(192)] and
            words(results/"words", "status")==[0], "Standalone indirect kernel mismatch")
    data = [(i*2654435761+0x80ff0001) % (1<<32) for i in range(16384)]
    require(words(results/"packed","combined")==[(a+3*b) % (1<<32) for a,b in zip(data,reversed(data))],
            "Moved data file did not recreate both GPU sources")
    if without_solver:
        require(set(packages) == {"standalone", "packed"}, "Unexpected standalone inventory")
        print("Standalone and packed relocation passed. Rejected three physical programs.")
        return
    for eye in ("", "-right"):
        layers = {tuple(v["images"][f"f{i:06d}{eye}.png"] for i in range(11)) for v in references.values()}
        require(len(layers) == 3, "Bypass, default and authored presentation must produce different motion")
    (results/"verified.json").write_text(json.dumps(references, indent=2)+"\n", encoding="utf8")
    print("Standalone, shared data, 65-body default, authored and bypass stereo relocation passed")


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--bin", required=True, type=Path)
    p.add_argument("--node", default=shutil.which("node"))
    p.add_argument("--work", type=Path, default=Path(os.getenv("FRAME_WORK", ROOT.parent/"engine-work")))
    p.add_argument("--output", type=Path)
    p.add_argument("--without-solver", action="store_true")
    args = p.parse_args()
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
        exercise(args.node, args.bin.resolve(), args.work.resolve(), args.output.resolve(), without_solver=args.without_solver)
    else:
        with tempfile.TemporaryDirectory(prefix="relocated-compute-") as folder:
            exercise(args.node, args.bin.resolve(), args.work.resolve(), Path(folder), without_solver=args.without_solver)
