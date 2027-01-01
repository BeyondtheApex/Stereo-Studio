"""Capture order-balanced, fixed-workload A/A and A/B results without changing the player.

Write into a new engine-work directory. Publish only through trends.py import,
after checking the logs, comparable frames and measurements. Never time a build.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import time

from host import HostCapture
from trends import loads, read_batch, require, schedule, source_path

from performance.players import activate, add_arguments, check_stereo, installed, stage


def run_process(argv, path, log, timeout):
    """Collect the same lifetime counters for native controls and installed players."""
    env = {k: v for k, v in os.environ.items()
           if k not in ("STUDIO_GPU_TRACE", "VK_LAYER_VALIDATE_SYNC", "VK_INSTANCE_LAYERS")}
    start = time.perf_counter()
    with log.open("xb") as stream:
        with subprocess.Popen(argv, cwd=path, stdout=stream, stderr=subprocess.STDOUT, env=env) as proc:
            try:
                code = proc.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
                raise
            host = HostCapture(proc).result()
    elapsed = time.perf_counter() - start
    return code,host,elapsed


def run(path, data, case, tag, rep, plan, timeout):
    settings = plan["settings"]
    cfg = plan["cases"][case]
    folder = path / f"{case}-{tag}-{rep:02d}"
    folder.mkdir()
    exe, source, digest = activate(path, data, case, tag, plan)
    frames = cfg["frames"] if rep >= 0 else 24
    warmup = settings["warmup"] if rep >= 0 else 0
    argv = [str(exe), "--program", str(source), "--headless", "--size", settings["size"],
            "--fps", str(settings["fps"]), "--rate", str(settings["rate"]), "--workers", "0",
            "--frames", str(frames), "--warmup", str(warmup), "--prewarm", "--prewarm-frames",
            "--no-capture", *cfg["flags"], "--metrics", str(folder / "frame.csv")]
    code,host,elapsed = run_process(argv, path, folder/"output.log", timeout)
    logs = (folder / "output.log").read_text(encoding="utf8", errors="replace")
    require(code == 0 and "Vulkan errors=0 warnings=0" in logs, f"{folder.name} failed\n{logs[-700:]}")
    hw = [s for s in logs.splitlines() if s.startswith(("device=", "raster_samples=", "avatar_vertices="))]
    require(len(hw) == 3 and "validation=0" in hw[0], "Missing device and quality information")
    require(all(host[k] and host[k] > 0 for k in ("cpu_ms", "peak_working_set_bytes",
                                                   "peak_commit_bytes", "cycles")), "Missing host counters")
    print(folder.name, f"{elapsed:.3f}s", flush=True)
    return dict(case=case, version=tag, rep=rep, log=folder.name, command=argv, source=digest,
                hardware=hw, host=host, elapsed=elapsed)


def machine(cpu):
    if sys.platform!="win32":
        raise ValueError("Process counters require Windows")
    import winreg
    key=r"HARDWARE\DESCRIPTION\System\CentralProcessor\0"
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE,key) as handle:
        model=" ".join(winreg.QueryValueEx(handle,"ProcessorNameString")[0].split())
        family=winreg.QueryValueEx(handle,"Identifier")[0]
    require(model==cpu or model.startswith(cpu+" "), "Unexpected CPU model "+model)
    return dict(model=model,family=family,logical=os.cpu_count(),os=list(sys.getwindowsversion()[:3]))


def capture(args):
    path = args.out.resolve()
    source_path(path / "results.json")
    frozen = args.frozen.resolve()
    require(not path.is_relative_to(frozen), "Keep results outside the frozen inputs")
    plan = loads.validate(frozen)
    system = machine(args.cpu)
    order = list(schedule(args.cases, args.rounds, reverse=args.reverse))
    require(set(args.cases) <= plan["cases"].keys(), "Unknown workload")
    require(not (args.physx_builds or args.provider_transition or args.adapter_builds or args.installed) or args.stereo,
            "PhysX transitions and installed packages require --stereo evidence first")
    players,sdk = stage(path,args.reference.resolve(),args.candidate and args.candidate.resolve(),
                        frozen,plan,args.physx_builds,args.provider_transition,args.adapter_builds)
    sources = {k: plan["inputs"][plan["cases"][k]["path"]] for k in args.cases}
    data = dict(protocol=2, machine=system, workload=loads.identity(plan), settings=plan["settings"],
                players=players, caseSources=sources, cpu=args.cpu, frozen=source_path(frozen / "workload.json"),
                args=dict(cases=args.cases,reverse=args.reverse), rounds=args.rounds, prime=[], runs=[])
    if sdk:
        data["physx"] = sdk
    if args.stereo:
        proof = args.stereo.resolve(strict=True)
        data["protocol"] = 3
        data["stereo"] = dict(source=source_path(proof),
                              hash=check_stereo(proof,players,sdk,args.cases,plan))
    if args.installed:
        data.update(protocol=4,deployment="installed")
        installed(path,data,prepare=True)
    start = time.perf_counter()
    for case in args.cases:
        for tag in "AC":
            data["prime"].append(run(path, data, case, tag, -1, plan, args.timeout))
    for case, tag, rep in order:
        data["runs"].append(run(path, data, case, tag, rep, plan, args.timeout))
    data["elapsed"] = time.perf_counter() - start
    require(all(loads.sha(path / name) == sha for name, sha in plan["inputs"].items()),
            "Assets changed during capture")
    raw = path / "results.json"
    draft = path / "pending.json"
    draft.write_text(json.dumps(data, ensure_ascii=False, indent=2, allow_nan=False) + "\n", encoding="utf8")
    read_batch(draft, frozen, args.cpu)
    draft.replace(raw)
    print(f"Verified {len(order)} processes in {data['elapsed']:.2f}s. Ready to import {raw}")


def main():
    cmd = argparse.ArgumentParser(description=__doc__)
    add_arguments(cmd)
    cmd.add_argument("--installed", action="store_true",
                     help="Install each package once before priming. Use a separate trend cohort.")
    cmd.add_argument("--stereo",type=Path,help="Validate and bind a separate equivalence.py verified.json")
    cmd.add_argument("--cases", nargs="+", default=["rigid", "mixed"])
    cmd.add_argument("--rounds", type=int, default=4)
    cmd.add_argument("--reverse", action="store_true", help="Reverse triplets for an independent confirmation")
    cmd.add_argument("--timeout", type=int, default=150, help="Seconds per process, never shorten a workload")
    cmd.add_argument("--cpu", required=True, help="CPU identity of the reference machine")
    args = cmd.parse_args()
    if args.timeout < 1 or not args.cpu.strip():
        cmd.error("A positive timeout and CPU name are required")
    capture(args)


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf8")
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError, subprocess.TimeoutExpired) as ex:
        sys.exit(str(ex))
