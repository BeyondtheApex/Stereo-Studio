"""Compare matching geometry, light and trace workloads without changing the player."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ENGINE = HERE.parents[3]
sys.path.insert(0, str(HERE.parents[1]))
from paired import calls, compare, digest, dump, execute, quantiles, require, samples, schedule

MODES = ("static", "fixed", "rebuild", "update", "peer", "dedicated")
CASES = (("fixed", "static", "fixed"), ("refit", "rebuild", "update"),
         ("peer", "update", "peer"), ("dedicated", "update", "dedicated"))
FIELDS = ("frame_ms", "submit_ms", "wait_ms")


def prepare(node, out):
    env = dict(os.environ)
    env["PATH"] = str(Path(env["VULKAN_SDK"]) / "Bin") + os.pathsep + env["PATH"]
    args = [node, ENGINE / "authoring/build.mjs", "--renderer"]
    program = out / "Grid.ir.json"
    inputs = [HERE / "Grid.ts", "--shaders", HERE / "shaders.json", "--out", program]
    subprocess.run(args + inputs, cwd=out, check=True, env=env)
    document = json.loads(program.read_text(encoding="utf8"))
    document["outputs"][0]["readback"] = True
    verify = out / "Verify.ir.json"
    dump(verify, document)
    subprocess.run(args + ["--verify", verify], cwd=out, check=True, env=env)
    return {p.name: digest(p) for p in (program, verify, *(out / ".studio/renderer").glob("*.spv"))}


def launch(exe, out, kind, mode, folder, warmup, frames):
    plan = out / ("Verify.ir.json" if kind == "verify" else "Grid.ir.json")
    text = execute([exe, plan, mode, kind, folder, str(warmup), str(frames)], folder, kind)
    if text is None:
        return None
    line, = [v for v in text.splitlines() if v.startswith("mode=")]
    device, = [v for v in text.splitlines() if v.startswith("device=")]
    cfg = dict(w.split("=", 1) for w in line.split())
    require((cfg["mode"], cfg["pass"]) == (mode, kind) and int(cfg["measured"]) == frames
            and int(cfg["warmup"]) == warmup and cfg["triangles"] == "65536" and cfg["rays"] == "524288",
            "Workload drift", line)
    require(int(cfg["peer"]) == int(mode in ("peer", "dedicated")), "Incorrect queue route", line)
    require(int(cfg["readback"]) == (frames * 1024 * 512 * 4 if kind == "verify" else 0),
            "Unexpected readback", line)
    rows = samples(folder, warmup, frames)
    for row in rows:
        require(row["version"] == (1 if mode == "fixed" else row["index"] + 1) and
                row["upload_bytes"] == row["version"] * 64, "Unexpected build or upload", folder, row)
        require((row["producer_ms"] >= 0) == (kind == "ticks"), "Mixed timing modes", folder)
    info = {"device": re.sub(r" validation=[01]", "", device), "work": cfg}
    if kind == "verify":
        pixels = folder / "pixels.bin"
        require(pixels.stat().st_size == frames * 1024 * 512 * 4, "Wrong image count", folder)
        info["pixels"] = digest(pixels)
    if kind == "api":
        counts = calls(folder)
        builds = 1 if mode == "fixed" else frames
        require(counts["vkCmdBuildAccelerationStructuresKHR"] == 2 * builds
                and counts["vkCmdTraceRaysKHR"] == frames and counts["vkCreateRayTracingPipelinesKHR"] == 1
                and counts["vkQueueSubmit2"] == (2 * frames + builds),
                "Unexpected AS/trace submission profile", folder, counts)
        info["calls"] = dict(counts)
    if kind == "ticks":
        info["gpu"] = quantiles(rows, ("producer_ms", "light_ms", "overlap_ms"))
        info["light_overlap"] = sum(r["overlap_ms"] for r in rows) / sum(r["light_ms"] for r in rows)
        info["concurrent_intervals"] = sum(r["overlap_ms"] > 0 for r in rows)
    if kind == "time":
        info["metrics"] = quantiles(rows, FIELDS)
        info["table"] = digest(folder / "samples.csv")
    return info


def summarize(out):
    records = json.loads((out / "measurements.json").read_text(encoding="utf8"))
    scenarios = list(schedule(CASES, records["pairs"]))
    runs = records["runs"]
    require(len(runs) == len(scenarios), "Incomplete measurement schedule")
    for (label, turn, role, mode), run in zip(scenarios, runs):
        require((label, turn, role, mode) == (run["case"], run["turn"], run["role"], run["work"]["mode"]),
                "Incorrect measurement order")
        folder = out / run["folder"]
        require(digest(folder / "samples.csv") == run["table"], "Changed samples", folder)
        rows = samples(folder, records["warmup"], records["frames"])
        require(quantiles(rows, FIELDS) == run["metrics"], "Metrics mismatch", folder)
    result = {"processes": len(runs), "measured_frames": len(runs) * records["frames"],
              "comparisons": compare(runs, FIELDS), "gpu": {r["work"]["mode"]: r for r in records["ticks"]}}
    dump(out / "summary.json", result)
    for label, value in result["comparisons"].items():
        print(label, "frame P95", value["frame_ms_p95"])
    for mode, value in result["gpu"].items():
        print(mode, "light overlap", value["light_overlap"])


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--exe", type=Path)
    p.add_argument("--node", default="node")
    p.add_argument("--pairs", type=int, default=12)
    p.add_argument("--warmup", type=int, default=45)
    p.add_argument("--frames", type=int, default=135)
    choice = p.add_mutually_exclusive_group()
    choice.add_argument("--measure", action="store_true")
    choice.add_argument("--api", action="store_true")
    choice.add_argument("--summarize", action="store_true")
    a = p.parse_args()
    out = a.out.resolve()
    if a.summarize:
        summarize(out)
        return
    require(a.exe, "Expected --exe pointing to studio_ray_study")
    exe = a.exe.resolve(strict=True)
    require(not a.measure or not out.exists() or not any(out.iterdir()), "Select a new measurement directory")
    out.mkdir(exist_ok=True, parents=True)
    records = {"plans": prepare(a.node, out), "binary": digest(exe), "verify": {}, "api": {},
               "warmup": a.warmup, "frames": a.frames, "pairs": a.pairs, "ticks": [], "runs": []}
    for mode in MODES:
        result = launch(exe, out, "verify", mode, out / "verify" / mode, 0, 8)
        if result is None:
            print("Unavailable:", mode)
            continue
        records["verify"][mode] = result
        print("Verified", mode, result["pixels"], flush=True)
    for group in (MODES[:2], MODES[2:]):
        require(len({records["verify"][k]["pixels"] for k in group if k in records["verify"]}) <= 1,
                "Output images differ", group)
    dump(out / "verification.json", records)
    if len(records["verify"]) != len(MODES):
        sys.exit(77)
    device = records["verify"]["fixed"]["device"]
    require(all(r["device"] == device for r in records["verify"].values()), "Device changed during validation")
    if a.api or a.measure:
        for mode in MODES:
            r = launch(exe, out, "api", mode, out / "api" / mode, 0, 4)
            require(r and r["device"] == device, "Unexpected device under API dump")
            records["api"][mode] = r
            print("API", mode, "submits", r["calls"]["vkQueueSubmit2"], flush=True)
        dump(out / "verification.json", records)
    if not a.measure:
        return
    require(a.pairs > 0 and a.frames >= 20 and a.warmup > 0, "Invalid paired run counts")
    for mode in MODES:
        r = launch(exe, out, "ticks", mode, out / "ticks" / mode, a.warmup, a.frames)
        require(r and r["device"] == device, "Calibrated 64-bit timestamps unavailable")
        records["ticks"].append(r)
    for index, (label, turn, role, mode) in enumerate(schedule(CASES, a.pairs)):
        folder = out / "time" / f"{index:03}-{label}-{turn:02}-{role}"
        r = launch(exe, out, "time", mode, folder, a.warmup, a.frames)
        require(r and r["device"] == device, "Device changed during measurement")
        records["runs"].append(dict(r, case=label, turn=turn, role=role, folder=str(folder.relative_to(out))))
        if index % 12 == 11:
            print("Measured", index + 1, "processes", flush=True)
    require(digest(exe) == records["binary"] and all(digest(out / (".studio/renderer" if name.endswith(".spv") else "")
            / name) == expected for name, expected in records["plans"].items()), "Programs changed during measurement")
    dump(out / "measurements.json", records)
    summarize(out)


if __name__ == "__main__":
    main()
