"""Compare asset activation at the pinned stereo quality and two cast sizes."""
import argparse
import itertools
import json
from pathlib import Path
import re
import statistics
import sys

from asset_reload import ROOT, check_asset_tasks
from transfer_cost import EDITS, assets, distribution, read_csv, sample, w

sys.path.insert(0, str(ROOT / "tools/performance"))
from host import HostCapture

sys.path.insert(0, str(ROOT / "tests/gpu"))
from paired import calls, compact_environment, runtime

CASES = (("cast", 2048), ("cast-16", 1024))
ORDERS = list(itertools.permutations(("base", "repeat", "candidate")))
STAGES = ("commit_ms", "reload_ms", "frame_ms", "gpu_ms", "wait_ms", "drain_ms", "asset_load_ms",
          "buffer_ms", "buffer_immediate_ms", "stage_ms", "queue_ms", "dispatch_ms")
TRAFFIC = ("buffer_copies", "geometry_bytes", "texture_bytes", "image_submits", "image_copies",
           "reused_geometry_bytes", "reused_images",
           "reused_buffers", "reused_stage", "decode_bytes")
ROUTE = ("buffer_submits", "staging_peak_bytes", "staging_peak_allocated", "geometry_staged_bytes",
         "geometry_copied_bytes", "copy_commands")
MEMORY = ("peak_working_set_bytes", "peak_commit_bytes", "page_faults")


def write(dest, doc):
    dest.write_text(json.dumps(doc, indent=2, allow_nan=False) + "\n", encoding="utf8")


def checks(player):
    # PhysX is inactive for this workload. Preserve the exact optional module
    # hash separately, including its absence in a built-in baseline.
    files = assets(player)
    module = files.pop("studio_physx.dll", None)
    return dict(exe=w.sha(player), common=files, module=module)


def workload_record(identity, run):
    work = dict(identity)
    work["device"] = re.sub(r" validation=[01]", "", identity["device"])
    work["edits"] = {k: run["samples"][k] for k in TRAFFIC}
    work["cold"] = {k: run["start"][k] for k in (*TRAFFIC, *ROUTE[:3]) if k in run["start"]}
    return work


def check_start(work, start, role):
    batches = work["cold"]["buffer_submits"]
    if isinstance(batches, dict):
        w.require(batches == {"base":"3", "candidate":"2"}, "Changed startup comparison")
        batches = batches["base" if role in ("base", "repeat") else "candidate"]
    w.require(start["buffer_submits"] == batches, "Wrong number of startup submissions")


def run_case(player, inputs, workload, directory, case, length, verify, optimized, api=None, programs=None,
             *, actor_log=True, edit_delay_ms=0, ordered_side=None):
    host = {}
    def capture(proc):
        host.update(HostCapture(proc).result())
    env = runtime("verify" if verify else "time")
    if api is not None:
        env = compact_environment(api, env)
    identity, row = sample(player, inputs, workload, directory, case=case, frame_count=length,
                           size=workload["settings"]["size"], shadow=1024, validate=verify,
                           timeout=180, capture=capture, env=env, actor_log=actor_log, edit_delay_ms=edit_delay_ms)
    log = (directory / "playback.log").read_text(encoding="utf8")
    check_asset_tasks(log)
    line, = (s for s in log.splitlines() if s.startswith("host_interval "))
    interval = dict(v.split("=", 1) for v in line.split()[1:])
    w.require(interval["available"] == "1" and int(interval["frames"]) == length, "Incomplete owner interval")
    w.require("start extent=1920x1080x2 shadow=1024 rate=120 " in identity["start"]
              and identity["raster"] == "raster_samples=4 depth_resolve=min", "Unexpected quality")
    totals = identity["totals"]
    w.require(totals["sim_steps"] == 0 and totals["render_readback_bytes"] == 1920 * 1080 * 8
              and totals["draws"] == length * (35 if case == "cast-16" else 7), "Wrong frame work")
    values = row["samples"]
    for i in range(EDITS):
        w.require(values["decode_bytes"][i] == values["texture_bytes"][i] == values["image_submits"][i] == 0
                  and values["reused_images"][i] == int(row["start"]["image_copies"])
                  and values["reused_stage"][i] == 1 and values["buffer_copies"][i] == 3
                  and 0 < values["geometry_bytes"][i] < values["reused_geometry_bytes"][i],
                  "Unchanged asset reloaded or changed bytes missing")
        if optimized:
            initial = int(row["start"]["frame_new_bytes"])
            w.require(int(row["start"]["frame_allocations"]) == values["frame_reused"][i] == 9
                      and values["frame_new_bytes"][i] == values["frame_allocations"][i] == 0
                      and values["frame_peak_bytes"][i] == values["frame_reused_bytes"][i] == initial > 0,
                      "Lost compatible per-frame storage")
            staged = values["geometry_staged_bytes"][i]
            copied = values["geometry_copied_bytes"][i]
            w.require(values["skin_point"][i] > (values["skin_point"][i-1] if i else 0)
                      and values["drain_ms"][i] == values["buffer_immediate_ms"][i] == 0
                      and values["buffer_submits"][i] == 1 and values["copy_commands"][i] == 5
                      and 0 < staged == values["staging_peak_bytes"][i] <= 4*1024*1024
                      and copied > 0 and staged + copied == values["geometry_bytes"][i],
                      "Lost non-blocking staged and device copy")
        else:
            w.require(values["buffer_submits"][i] == (2 if case == "cast-16" else 1),
                      "Baseline transfer schedule changed")
    w.require(all(host[k] is not None for k in MEMORY), "Windows process counters required")
    row.update(host=host, interval=interval)
    for name in ("active.png", "active-right.png", "program.ir.json"):
        row["files"][name] = w.sha(directory / name)
    record = workload_record(identity, row)
    if ordered_side:
        # Both sides copy the same bytes. The actor-first version packs the
        # two smaller stage buffers into the final mesh batch.
        record["cold"]["buffer_submits"] = dict(base="3", candidate="2")
        check_start(record, row["start"], ordered_side)
    if programs is not None:
        # The transition harness has already proved equality of every
        # non-module field and every shader instruction. Keep both exact
        # file hashes here and the loaded file in the per-run evidence.
        active = record.pop("program")
        w.require(active == w.sha(inputs / workload["cases"][case]["path"]) == row["files"]["program.ir.json"]
                  and active in programs.values(), "Unapproved program transition")
        record["programs"] = programs
    write(directory / "result.json", dict(work=record, observation=row))
    return record, row


def schedule(rounds):
    for turn in range(rounds):
        for case, length in (CASES if turn % 2 == 0 else reversed(CASES)):
            for role in ORDERS[turn % len(ORDERS)]:
                yield turn, case, length, role


def warmup():
    for case, length in CASES:
        for role in ("base", "candidate"):
            yield -1, case, length, role


def inspect(out, record):
    runs = []
    for sample in record["runs"]:
        path = out / sample["directory"]
        w.require(w.sha(path / "result.json") == sample["digest"], "Result changed")
        data = w.read(path / "result.json")
        row = data["observation"]
        logged = record.get("kind") != "asset-owner-control"
        w.require(logged == ("actors.csv" in row["files"]) == (out / sample["directory"] / "actors.csv").is_file()
                  and logged == (data["work"]["poses"] is not None), "Changed actor audit scope")
        w.require(data["work"] == record["work"][sample["case"]], "Workload changed")
        check_start(data["work"], row["start"], sample["role"])
        w.require(all(w.sha(path / k) == v for k, v in row["files"].items()), "Raw files changed")
        if "programs" in record:
            side = "base" if sample["role"] in ("base", "repeat") else "candidate"
            expected = record["programs"][sample["case"]]
            w.require(data["work"]["programs"] == expected and row["files"]["program.ir.json"] == expected[side],
                      "Wrong program for this transition side")
        runs.append(dict(row, **sample))
    return runs


def summarize(out):
    record = w.read(out / "measurements.json")
    observations = inspect(out, record)
    if "warmups" in record:
        first = inspect(out, dict(record, runs=record["warmups"]))
        w.require([(r["case"], r["role"]) for r in first] ==
                  [(case, role) for _, case, _, role in warmup()], "Missing warmup")
    order = list(schedule(record["rounds"]))
    w.require(len(observations) == len(order) and
              all((r["turn"], r["case"], r["role"]) == (turn, case, role)
                  for r, (turn, case, length, role) in zip(observations, order)), "Wrong run order")
    result = {}
    for case, length in CASES:
        groups = sorted((r for r in observations if r["case"] == case), key=lambda r: r["turn"])
        for row in groups:
            frames = list(read_csv(out / row["directory"] / "frames.csv"))
            costs = row["samples"]
            # Count the slot recycling the upload as well as the edit. This
            # catches stalls that were merely moved out of the commit frame.
            windows = [frames[n-1:n+5] for n in row["cuts"]]
            w.require(all(len(window) == 6 for window in windows), "Missing neighbouring frames")
            for key in ("frame_ms", "gpu_ms"):
                durations = [[float(f[key]) for f in window] for window in windows]
                costs["window_max_"+key] = [max(values) for values in durations]
                costs["window_sum_"+key] = [sum(values) for values in durations]
            for key in ("skin_ms", "shadow_ms", "surface_ms", "style_ms"):
                costs[key] = [float(frames[n][key]) for n in row["cuts"]]
            costs["other_install_ms"] = [install - drain - upload for install, drain, upload in
                zip(costs["asset_load_ms"], costs["drain_ms"], costs["buffer_ms"], strict=True)]
        metrics = (*STAGES, "other_install_ms", "skin_ms", "shadow_ms", "surface_ms", "style_ms",
                   "window_max_frame_ms", "window_sum_frame_ms", "window_max_gpu_ms", "window_sum_gpu_ms")
        sides = {role: [r for r in groups if r["role"] == role] for role in ORDERS[0]}
        report = result[case] = dict(processes=len(groups), frames=length * len(groups),
                                     edits=EDITS * len(groups), paired={}, totals={})
        for role, runs in sides.items():
            stages = {key: distribution([v for r in runs for v in r["samples"][key]]) for key in metrics}
            report["totals"][role] = dict(
                stages=stages, late_frames=sum(r["late"] for r in runs),
                late_edits=sum(t > 1000 / 90 for r in runs for t in r["samples"]["frame_ms"]),
                late_windows=sum(t > 1000 / 90 for r in runs for t in r["samples"]["window_max_frame_ms"]),
                **{k: distribution([r["host"][k] for r in runs]) for k in MEMORY})
        def numbers(r):
            values = {key: statistics.median(r["samples"][key]) for key in metrics}
            values.update({key: r["host"][key] for key in MEMORY})
            values.update(all_frame_p95=r["frames"]["p95"], all_gpu_p95=r["gpu"]["p95"],
                          owner_cycles=int(r["interval"]["main_cycles"]), cold_ms=float(r["start"]["asset_load_ms"]))
            return values
        measures = {role: [numbers(r) for r in runs] for role, runs in sides.items()}
        for key in measures["base"][0]:
            base, repeat, candidate = ([r[key] for r in measures[role]] for role in ORDERS[0])
            deltas = [b-a for a, b in zip(base, candidate, strict=True)]
            noise = [abs(b-a) for a, b in zip(base, repeat, strict=True)]
            report["paired"][key] = dict(base=statistics.median(base), candidate=statistics.median(candidate),
                repeat=statistics.median(repeat), delta=statistics.median(deltas), control_abs=statistics.median(noise),
                delta_repeat=statistics.median(b-a for a,b in zip(repeat,candidate,strict=True)),
                control_p95=distribution(noise)["p95"],
                lower=sum(v < 0 for v in deltas), deltas=deltas, controls=noise)
        print(case, "paired edit", report["paired"]["frame_ms"]["delta"],
              "peak commit", report["paired"]["peak_commit_bytes"]["delta"])
    write(out / "summary.json", result)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--out", type=Path, required=True)
    for name in ("inputs", "base", "candidate", "reference", "verified"):
        p.add_argument("--" + name, type=Path)
    p.add_argument("--rounds", type=int, default=6)
    mode = p.add_mutually_exclusive_group()
    mode.add_argument("--measure", action="store_true")
    mode.add_argument("--api", action="store_true", help="Trace both players separately under API dump")
    mode.add_argument("--summarize", action="store_true")
    args = p.parse_args()
    out = args.out.resolve()
    if args.summarize:
        summarize(out)
        return
    w.require(args.inputs and args.base and args.candidate, "Missing input set or players")
    w.require(args.rounds > 0 and args.rounds % 6 == 0, "Use balanced process positions")
    inputs = args.inputs.resolve(strict=True)
    workload = w.validate(inputs)
    players = {name: path.resolve(strict=True) for name, path in
               (("base", args.base), ("candidate", args.candidate), ("reference", args.reference)) if path}
    binaries = {name: checks(path) for name, path in players.items()}
    w.require(binaries["base"]["common"] == binaries["candidate"]["common"], "Player dependencies differ")
    record = dict(inputs=w.identity(workload), binaries=binaries, rounds=args.rounds, work={}, routes={}, runs=[])
    if args.measure or args.api:
        w.require(args.verified, "Supply the synchronized verification output")
        verified = args.verified.resolve(strict=True)
        diag = w.read(verified / "verification.json")
        w.require(record["inputs"] == diag["inputs"] and all(b == diag["binaries"][name] for name, b in binaries.items()),
                  "Player or workload changed after verification")
        inspect(verified, diag)
        record["work"] = diag["work"]
        record["routes"] = diag["routes"]
        record["verified"] = str(verified)
        if args.api:
            order = ((0, case, n, side) for case, n in CASES for side in ("base", "candidate"))
            record["api"] = {}
        else:
            record["warmups"] = []
            order = itertools.chain(warmup(), schedule(args.rounds))
    else:
        order = ((0, case, n, side) for case, n in CASES for side in players)
    out.mkdir(parents=True, exist_ok=False)
    for turn, case, length, role in order:
        side = "base" if role == "repeat" else role
        folder = out / (f"{case}-{turn:02}-{role}" if turn >= 0 else f"warmup-{case}-{role}")
        api = out / "dump" / folder.name if args.api else None
        identity, row = run_case(players[side], inputs, workload, folder, case, length,
                                 not (args.measure or args.api), side == "candidate", api)
        if args.api:
            record["api"].setdefault(case, {})[side] = dict(calls(api))
        first = record["work"].setdefault(case, identity)
        drift = [name for name, value in identity.items() if first.get(name) != value]
        w.require(not drift, f"Changed geometry, output or stage workload {drift}")
        route = {k: row["samples"][k] for k in ROUTE if k in row["samples"]}
        routes = record["routes"].setdefault(case, {})
        w.require(routes.setdefault(side, route) == route, "Transfer schedule changed after verification")
        record["warmups" if turn < 0 else "runs"].append(dict(turn=turn, case=case, role=role, directory=folder.name,
                                   digest=w.sha(folder / "result.json")))
        print(case, turn, role, row["cuts"], row["host"]["peak_commit_bytes"], flush=True)
    w.require(w.validate(inputs) == workload and all(checks(path) == binaries[name] for name, path in players.items()),
              "Player or workload changed")
    if args.api:
        for case, group in record["api"].items():
            before, after = group["base"], group["candidate"]
            for name in ("vkCreateBuffer", "vkDestroyBuffer"):
                w.require(before[name] - after[name] == EDITS * (9 + 2), f"Incorrect slot reuse in {name}")
            extra = int(case == "cast-16")
            w.require(before["vkQueueSubmit2"] - after["vkQueueSubmit2"] == EDITS * extra
                      and before["vkWaitSemaphores"] - after["vkWaitSemaphores"] == EDITS * (1 + extra)
                      and after["vkCmdCopyBuffer"] - before["vkCmdCopyBuffer"] == EDITS * 2,
                      "Unexpected number of copies, submits or waits")
            for name in ("vkCmdDraw", "vkCmdDrawIndexed", "vkCmdDispatch", "vkCmdCopyBufferToImage",
                         "vkCmdCopyImageToBuffer"):
                w.require(before[name] == after[name], f"API work changed in {name}")
        write(out / "api.json", record)
        return
    write(out / ("measurements.json" if args.measure else "verification.json"), record)
    if args.measure:
        summarize(out)


if __name__ == "__main__":
    main()
