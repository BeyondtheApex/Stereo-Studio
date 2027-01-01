"""One TypeScript plan, independent joint producers, the player's actual stereo Skin."""
import argparse
from contextlib import ExitStack
import csv
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile

from records import digest, eyes, require

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT/"tests/gpu"))
from process_exchange import inherited, line, start

FRAMES = 15
ENV = dict(os.environ, STUDIO_GPU_TRACE="1", VK_LAYER_VALIDATE_SYNC="1")


def run(args, log, *, error=None):
    with log.open("wb") as sink:
        result = subprocess.run(args, cwd=ROOT, env=ENV, stdout=sink, stderr=subprocess.STDOUT, timeout=60)
    text = log.read_text(encoding="utf8", errors="replace")
    if error:
        require(result.returncode and error in text, (args, error, text[-2200:]))
    else:
        require(not result.returncode, (args, log, text[-2200:]))
    return text


def extract(text, prefix):
    return [dict((k, int(v)) for k, v in re.findall(r"(\w+)=(\d+)", line))
            for line in text.splitlines() if line.startswith(prefix+" ")]


def compile_ir(args, work, mode, axis="mirror"):
    source = json.loads(subprocess.check_output([args.check, "--describe"], timeout=15))
    path = work/(mode if axis == "mirror" else axis)
    layout = path.with_suffix(".json")
    settings = dict(mode=mode, axis=axis, source=source)
    entry, extra = HERE/"retarget.ts", []
    if getattr(args, "world", False):
        settings.update(rows=65, capacity=65, sample="presented")
        variant = work/"case.txt"
        variant.write_text("extra", encoding="ascii")
        entry, extra = HERE/"joint_world.ts", ["--asset", "case="+str(variant)]
    layout.write_text(json.dumps(settings), encoding="utf8")
    ir = path.with_suffix(".ir.json")
    run([args.node, ROOT/"authoring/build.mjs", entry, "--out", ir, "--asset",
         "settings="+str(layout), *extra], path.with_suffix(".build.log"))
    return ir


def launch(args, work, shared, module):
    output = work/("shared" if shared else "host")
    program = work
    shutil.copy2(module, program/"joints.dll")
    entry = program/"project.ts"
    shutil.copy2(HERE/"retarget-project.ts", entry)
    flags = ["--set", "--profile"] if args.world else []
    run([args.node, ROOT/"tools/launcher/launch.mjs", entry, "--bin", args.host.parent, "--out", output, "--prepare", *flags],
        work/"prepare.log")
    log = output/"play.log"
    command = [args.host, output/"launch.json"]
    if shared:
        with ExitStack() as peers:
            writer = start(peers, [args.check, "--share"], env=ENV)
            with ExitStack() as handles:
                packet = bytearray()
                allowed = []
                for i in range(3):
                    info = bytes.fromhex(line(writer, b"INFO ").decode("ascii"))
                    refs = [int(x) for x in line(writer, b"HANDLES ").split()]
                    local = handles.enter_context(inherited(writer, refs))
                    packet += struct.pack("<I", i)+info+struct.pack("<3Q", *local)
                    allowed.extend(local)
                startup = subprocess.STARTUPINFO(lpAttributeList={"handle_list": allowed})
                sink = peers.enter_context(log.open("wb"))
                proc = peers.enter_context(subprocess.Popen(command, cwd=work, env=ENV, stdin=subprocess.PIPE,
                                           stdout=sink, stderr=subprocess.STDOUT, startupinfo=startup, close_fds=True))
                peers.callback(lambda: proc.kill() if proc.poll() is None else None)
            proc.communicate(packet, timeout=50)
            require(proc.returncode == 0, (proc.returncode, log.read_text(encoding="utf8", errors="replace")[-1800:]))
            proof, _ = writer.communicate(timeout=20)
            require(writer.returncode == 0 and b"returned=3" in proof, proof)
            (work/"external.log").write_bytes(proof)
    else:
        run(command, log)
        # The player intentionally refuses to overwrite an earlier take.
        # Keep the original outputs and rerun the unmodified launch request.
        (output/"layers").rename(output/"first")
        (output/"frames.csv").rename(output/"first.csv")
        run(command, output/"replay.log")
        require(all(eyes(output/"first", i) == eyes(output/"layers", i) for i in range(FRAMES)),
                "Offline replay drift")
    return output


def baseline(args, work, mode):
    ir = compile_ir(args, work, mode)
    out = work/mode
    out.mkdir()
    run([args.host.with_name("studio.exe"), "--program", ir, "--headless", "--workers", "2",
         "--validate", "--no-capture", "--frames", str(FRAMES), "--fps", "90", "--rate", "120",
         "--size", "768x432", "--shadow", "256", "--metrics", out/"frames.csv", "--sequence", out/"layers",
         *(["--profile"] if args.world else [])],
        out/"play.log")
    return out


def evidence(folder, base_upload=None, world=False):
    text = (folder/"play.log").read_text(encoding="utf8", errors="replace")
    require("Vulkan errors=0 warnings=0" in text, text[-1500:])
    outputs = extract(text, "gpu_outputs")
    require(len(outputs) == FRAMES and all(r["frame"] == i and r["submissions"] == 1 and
            r["views"] == 2+world and r["batches"] == 1+world and r["pipelines"] == 1+world and
            r["read_bytes"] == 768*432*8
            for i, r in enumerate(outputs)), outputs)
    with (folder/"frames.csv").open(encoding="utf-8-sig") as stream:
        frames = list(csv.DictReader(stream))
    require(len(frames) == FRAMES and all(int(r["frame"]) == i for i, r in enumerate(frames)), "Frame loss")
    palettes, operations = extract(text, "gpu_palette"), extract(text, "gpu_geometry")
    if world:
        require("physics=direct " in text and len(operations) == FRAMES, "Missing Vulkan physics or compute")
        require(all(int(row["tick"]) == i*120//90 and not int(row["host_steps"]) and
                    int(row["actors"]) == 2 for i, row in enumerate(frames)), "World, cast or timeline drift")
        require(sum(int(row["px_publish_submits"]) for row in frames) == int(frames[-1]["tick"]) and
                all(not int(row["px_host_bytes"]) for row in frames), "Duplicate publish or host physics transfer")
        require(all(bool(int(row["sim_blend_output_bytes"])) == (i >= 2) for i, row in enumerate(frames)),
                "Missing interpolated device publication")
        require(all(r["aliases"] == 2 and not r["copies"] and not r["blits"] for r in outputs),
                "Pipeline did not share the producer images")
    if base_upload is None:
        require(not palettes and (world or not operations), "Traditional skin entered computed palette path")
    else:
        require(len(palettes) == len(operations) == FRAMES, (palettes, operations))
        require(all(r["joints"] == 178 and r["base_upload"] == base_upload for r in palettes), palettes)
        require(all(not r["readback_bytes"] and not r["copied_bytes"] for r in operations), operations)
    control = {k: sum(int(row[k]) for row in frames) for k in
               ("px_submits", "px_solve_submits", "px_publish_submits", "px_host_bytes", "sim_blend_output_bytes")
               if k in frames[0]}
    return dict(output=outputs, records=extract(text, "gpu_records"), compute=operations, physics=control,
                layers=[eyes(folder/"layers", i) for i in range(FRAMES)], trace=digest(folder/"play.log"),
                metrics=digest(folder/"frames.csv"))


def check_inputs(live, direct, reference, shared):
    records = live["records"]
    require(len(records) == FRAMES, records)
    expected = ([0, 73, 73, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0] if shared else
                [0, 73, 73, 73, 0, 0, 0, 73, 4, 3, 0, 73, 73, 3, 73])
    held = {1, 2} if shared else {1, 2, 3, 7, 11, 12, 14}
    versions = ([0, 1, 2, 3, 3, 3, 3, 3, 3, 4, 5, 5, 5, 5, 5] if shared else
                [0, 1, 2, 2, 3, 3, 3, 4, 5, 6, 7, 8, 8, 9, 10])
    last = 0
    for i, r in enumerate(records):
        if i and versions[i] != versions[i-1]:
            last = round(i*1e9/90)
        require(r["generation"] == 1 and r["world"] == records[0]["world"] and r["frame"] == i
                and r["sequence"] == versions[i] and r["count"] == expected[i] and r["sample_ns"] == last, (i, r))
        if shared:
            require(not r["upload"] and (r["offset"] == 2*r["stride"] and r["ready"] == 1
                    if r["count"] else not r["offset"] and not r["ready"]), r)
        else:
            require(not r["offset"] and not r["ready"] and r["upload"] ==
                    (r["stride"]*r["count"] if r["count"] else 4 if i in (4, 5, 6, 10) else 0), r)
        upload = live["compute"][i]["uploads"]
        require(not upload if i else upload > 0, "Binding tables must be static")
        require(live["output"][i]["upload_bytes"] == direct["output"][i]["upload_bytes"]+upload+r["upload"], r)
        a, b, c = (data["layers"][i] for data in (direct, reference, live))
        require(all(left != right for left, right in zip(a, b)) and a[0] != a[1], ("Empty stereo control", i))
        if i == 9:
            require(all(v != x and v != y for x, y, v in zip(a, b, c)), "No rotated output")
        else:
            require(c == (b if i in held else a), ("Incorrect output", i, a, b, c))


def exercise(args, work):
    shared = args.case != "host"
    args.world = args.case == "world"
    ir = compile_ir(args, work, "track")
    if not shared:
        camera = work/"camera.ir.json"
        case = work/"case.txt"
        case.write_text("camera-only")
        run([args.node, ROOT/"authoring/build.mjs", ROOT/"tests/gpu/Views.ts", "--out", camera,
             "--asset", "case="+str(case)], work/"camera.log")
        for axis in ("mirror", "proper"):
            plan = ir if axis == "mirror" else compile_ir(args, work, "track", axis)
            log = run([args.check, args.host.parent, plan, args.module, axis, camera], work/(axis+".log"))
            for item in re.findall(r"^matrix_checks=.*", log, re.M):
                print(item)
            require("matrix_checks=1602" in log and ("candidate_rejected=11" in log or axis == "proper"), log[-1200:])
            if axis == "mirror":
                swaps = re.findall(r"^gpu_compute_rebind old_readers=(\d+) enabled=(\d) inputs=(\d+) palettes=(\d+)", log, re.M)
                readers = [tuple(map(int, row)) for row in swaps]
                require(readers == [(3, 0, 0, 0), (0, 1, 1, 3)]+[(1, 0, 0, 0), (0, 1, 1, 3)]*2 and
                        "live_swaps=6 live_readers=3 rejected=1 epoch=1" in log, readers)
                require("frozen_bytes=460800 released=1" in log,
                        "Missing exact frozen camera comparison after a scene replacement")
                print("Retarget freeze matched all 320x180 RGBA16F bytes and released its budget")
    live = evidence(launch(args, work, shared, args.module), 178*64, args.world)
    direct = evidence(baseline(args, work, "direct"), world=args.world)
    reference = evidence(baseline(args, work, "reference"), 178*64, args.world)
    check_inputs(live, direct, reference, shared)
    if shared:
        # The same application and same frames, through two independently
        # loaded native providers. Include the nontrivial rotation.
        comparison = work/"comparison"
        comparison.mkdir()
        shutil.copy2(ir, comparison/ir.name)
        shutil.copytree(work/".studio", comparison/".studio")
        provider = args.host_module or args.module.with_name("studio_tracker_host.dll")
        peer = evidence(launch(args, comparison, False, provider), 178*64, args.world)
        check_inputs(peer, direct, reference, False)
        for i in (1, 2, 9):
            require(live["layers"][i] == peer["layers"][i], ("External/host skin mismatch", i))
    else:
        independent = evidence(baseline(args, work, "constant"), 0)
        require(all(a["upload_bytes"] == b["upload_bytes"]+178*64 for a, b in
                    zip(direct["output"], independent["output"])), "Unneeded palette upload")
    proof = dict(module=digest(args.module), player=digest(args.host), program=digest(ir),
                 live=live, direct=direct, reference=reference)
    if shared:
        require(live["physics"] == peer["physics"] == reference["physics"] == direct["physics"],
                "Different producer workload")
        proof.update(peer=peer, host_module=digest(provider))
    (work/"evidence.json").write_text(json.dumps(proof, indent=2), encoding="utf8")
    print("retarget", args.case, "eyes", FRAMES*2, "record_bytes", sum(r["upload"] for r in live["records"]),
          "static_bytes", live["compute"][0]["uploads"], "return_slots", 3 if shared else 0)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--node", default=shutil.which("node"))
    for name in ("host", "check", "module"):
        parser.add_argument("--"+name, type=lambda x: Path(x).resolve(strict=True), required=True)
    parser.add_argument("--case", choices=("host", "shared", "world"), required=True)
    parser.add_argument("--keep", type=Path)
    parser.add_argument("--host-module", type=lambda x: Path(x).resolve(strict=True))
    args = parser.parse_args()
    if args.keep:
        args.keep.mkdir(parents=True, exist_ok=False)
        exercise(args, args.keep.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="studio-joints-") as root:
            exercise(args, Path(root))
