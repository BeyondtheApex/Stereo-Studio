"""Cross-frame transfer study. Timings exclude validation, API traces and GPU timestamp queries."""
import argparse
import csv
import json
from pathlib import Path
from statistics import fmean
import sys

import run
from paired import calls, compare, digest, dump, execute, quantiles, require, samples, schedule

SLOTS = 3
ROUTES = ("shared", "transfer")
FIELDS = ("frame_ms", "latency_ms", "put_ms", "submit_ms", "wait_ms", "get_ms")


def coverage(spans):
    end = total = 0
    for a, b in sorted(spans):
        require(0 < a <= b, "Unordered timestamps")
        if b > end:
            total += b - max(a, end)
            end = b
    return total


def intervals(folder, warm, frames, uploading, clock):
    with (folder / "ticks.csv").open(encoding="utf8", newline="") as fp:
        rows = [{k: int(v) for k, v in r.items()} for r in csv.DictReader(fp)]
    require(len(rows) == warm + frames + SLOTS, "Missing GPU stamps", folder)
    transfer, shader = [], []
    for i, r in enumerate(rows):
        require(r["index"] == i, "Missing GPU work", folder)
        t0, t1 = r["transfer_begin"], r["transfer_end"]
        s0, s1 = r["shader_begin"], r["shader_end"]
        require(t1 <= s0 if uploading else s1 <= t0, "Dependency overlap", folder)
        if warm <= i < warm + frames:
            transfer.append((t0, t1))
            shader.append((s0, s1))
    a, b, union = coverage(transfer), coverage(shader), coverage(transfer + shader)
    common = a + b - union
    require(min(a, b) >= common >= 0 and min(a, b) > 0, "Invalid GPU coverage", folder)
    factor = float(clock["period"]) / 1e6 / frames
    return dict(transfer_ms=a * factor, shader_ms=b * factor, covered_ms=union * factor,
                overlap_ms=common * factor, overlap_ratio=common / min(a, b))


def check_calls(folder, data):
    actual = calls(folder)
    n = data["submitted"]
    puts, gets = [data[k] // data["bytes"] for k in ("sent", "received")]
    buffers = data["staging"] // data["bytes"]
    expected = dict(vkQueueSubmit2=data["submits"], vkWaitSemaphores=n, vkCmdDispatch=n,
                    vkCmdWriteTimestamp2=0, vkCreateQueryPool=0, vkCreateBuffer=buffers, vkDestroyBuffer=buffers,
                    vkCreateImage=SLOTS, vkDestroyImage=SLOTS, vkCmdCopyBufferToImage=puts, vkCmdCopyImageToBuffer=gets,
                    vkCmdPipelineBarrier2=n + puts + 2 * gets + data["handoffs"])
    require(all(actual[k] == v for k, v in expected.items()), "Unexpected API trace", folder,
            {k: [v, actual[k]] for k, v in expected.items() if actual[k] != v})
    return actual


def launch(exe, source, folder, route, case, kind, warm, frames):
    w, h = case["width"], case["height"]
    task = case["task"]
    args = [exe, route, "stream-" + task, kind, folder, str(w), str(h), str(warm), str(frames)]
    if "asset" in case:
        args.append(source / case["asset"])
    text = execute(args, folder, kind)
    if text is None:
        return None
    device, = [s.split(" validation=")[0] for s in text.splitlines() if s.startswith("device=")]
    require(" Vulkan=1.4 " in device, "Unexpected API")
    data = {k: int(v) for k, v in run.options(text, "stream").items()}
    separate, verify, uploading = route == "transfer", kind == "verify", task == "upload"
    n = warm + frames + SLOTS
    size = w * h * 4
    puts = n if uploading else SLOTS
    gets = (SLOTS if verify else 0) if uploading else n
    handoffs = 2 * n - (0 if gets else SLOTS) if separate else 0
    expected = dict(slots=SLOTS, bytes=size, submitted=n, sent=size * puts, received=size * gets,
                    handoffs=handoffs, submits=n + (puts + gets if separate else 0),
                    staging=size * SLOTS * (2 if gets else 1), delayed=SLOTS if verify else 0)
    require(all(data[k] == v for k, v in expected.items()) and (data["owner"] != data["graphics"]) == separate,
            "Transfer profile drift", data, expected)
    info = dict(device=device, route=route, traffic=data)
    rows = samples(folder, warm, frames)
    for row in rows:
        generation = int(row["index"]) // SLOTS + 1
        transfers = generation + int(not uploading)
        require(row["point"] == generation + (transfers if separate else 0), "Stale generation", folder, row)
    if verify:
        require((folder / "pixels.bin").stat().st_size == size, "Invalid output size")
        info["pixels"] = digest(folder / "pixels.bin")
    elif kind == "api":
        info["calls"] = check_calls(folder, data)
    elif kind == "ticks":
        info["clock"] = run.options(text, "clock")
        info["timestamps"] = digest(folder / "ticks.csv")
        info["intervals"] = intervals(folder, warm, frames, uploading, info["clock"])
    else:
        info["table"] = digest(folder / "samples.csv")
        info["metrics"] = metrics(rows)
    return info


def metrics(rows):
    result = quantiles(rows, FIELDS)
    # The mean interval between retirements accounts for bursty returns.
    result["period_ms"] = dict(mean=fmean(r["frame_ms"] for r in rows))
    return result


def disabled(exe, out, kinds):
    result = {}
    for kind in kinds:
        group = result[kind] = {}
        for route in ("shared", "without-core", "without-ext", "without-transfer"):
            case = dict(task="cycle", width=391, height=257)
            info = run.launch(exe, out, out / "disabled" / kind / route, route, case, kind, 0, 4)
            require(info, "Unavailable baseline", route)
            group[route] = info
            require(info["traffic"] == group["shared"]["traffic"], "Unexpected fallback", route)
            if kind == "verify":
                require(info["pixels"] == group["shared"]["pixels"], "Fallback pixel mismatch", route)
    return result


def verify(exe, out, full):
    work = {task: dict(task=task, width=391, height=257) for task in ("upload", "read")}
    if full:
        work = run.workloads(exe, out, True)
        del work["small"]
    doc = dict(binary=digest(exe), work=work, disabled=disabled(exe, out, ["verify", "api"] if full else ["verify"]))
    device = None
    modes = [("verify", 3, 9)]
    if full:
        modes.extend([("api", 3, 9), ("ticks", 9, 36)])
    for kind, warm, frames in modes:
        doc[kind] = {}
        for name, case in work.items():
            group = doc[kind][name] = {}
            for route in ROUTES:
                info = launch(exe, out, out / kind / name / route, route, case, kind, warm, frames)
                if not info:
                    print("Unavailable", route, kind)
                    sys.exit(77)
                device = device or info["device"]
                require(info["device"] == device, "Device changed")
                group[route] = info
                if kind == "verify":
                    require(info["pixels"] == group["shared"]["pixels"], "Transfer mismatch", name)
            print(kind, name, case["task"], [r.get("intervals", r["traffic"]["handoffs"]) for r in group.values()],
                  flush=True)
        dump(out / "verification.json", doc)


def verified(exe, source):
    doc = json.loads((source / "verification.json").read_text(encoding="utf8"))
    require(doc["binary"] == digest(exe), "Binary changed")
    require(set(doc["work"]) == {"studio", "companion", "dense", "regular"}, "Expected --api")
    disabled = doc["disabled"]
    for route in ("shared", "without-core", "without-ext", "without-transfer"):
        root = source / "disabled"
        require(digest(root / "verify" / route / "pixels.bin") == disabled["verify"][route]["pixels"]
                == disabled["verify"]["shared"]["pixels"], "Fallback pixels changed")
        api = root / "api" / route
        actual = calls(api)
        require(actual == disabled["api"][route]["calls"], "Fallback API trace changed")
        run.check_api(actual, api, route, disabled["api"][route]["traffic"], 4)
    for name, case in doc["work"].items():
        if "asset" in case:
            require(digest(source / case["asset"]) == case["digest"], "Asset changed")
        for route in ROUTES:
            require(digest(source / "verify" / name / route / "pixels.bin") == doc["verify"][name][route]["pixels"]
                    == doc["verify"][name]["shared"]["pixels"], "Verified pixels changed")
            api = doc["api"][name][route]
            require(check_calls(source / "api" / name / route, api["traffic"]) == api["calls"], "API trace changed")
            ticks, folder = doc["ticks"][name][route], source / "ticks" / name / route
            require(digest(folder / "ticks.csv") == ticks["timestamps"] and
                    intervals(folder, 9, 36, case["task"] == "upload", ticks["clock"]) == ticks["intervals"],
                    "Timestamp evidence changed")
    return doc


def order(doc):
    return schedule([(name, "shared", "transfer") for name in doc["work"]], doc["pairs"])


def summarize(out):
    doc = json.loads((out / "measurements.json").read_text(encoding="utf8"))
    for case, run in zip(order(doc), doc["runs"], strict=True):
        require(case == (run["case"], run["turn"], run["role"], run["route"]), "Invalid process order")
        folder = out / run["folder"]
        require(digest(folder / "samples.csv") == run["table"] and
                metrics(samples(folder, doc["warmup"], doc["frames"])) == run["metrics"], "Changed samples", folder)
    result = compare(doc["runs"], FIELDS)
    periods = compare(doc["runs"], ("period_ms",), ("mean",))
    for label, values in result.items():
        values["mean_period_ms"] = periods[label]["period_ms_mean"]
        print(label, "period", values["mean_period_ms"], "P95", values["frame_ms_p95"])
    dump(out / "summary.json", dict(processes=len(doc["runs"]), frames=len(doc["runs"]) * doc["frames"],
                                    comparisons=result))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--exe", type=Path)
    parser.add_argument("--verified", type=Path)
    parser.add_argument("--warmup", type=int, default=15)
    parser.add_argument("--frames", type=int, default=60)
    parser.add_argument("--pairs", type=int, default=6)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--api", action="store_true")
    modes.add_argument("--measure", action="store_true")
    modes.add_argument("--summarize", action="store_true")
    a = parser.parse_args()
    out = a.out.resolve()
    if a.summarize:
        summarize(out)
        return
    exe = a.exe.resolve(strict=True)
    require(a.measure == bool(a.verified), "--measure requires --verified")
    if not a.measure:
        out.mkdir(exist_ok=True, parents=True)
        verify(exe, out, a.api)
        return
    require(a.pairs > 0 and a.pairs % 6 == 0 and a.warmup >= SLOTS and a.frames >= 20, "Invalid schedule")
    source = a.verified.resolve(strict=True)
    doc = verified(exe, source)
    doc.update(pairs=a.pairs, frames=a.frames, warmup=a.warmup, runs=[], source=str(source))
    out.mkdir(parents=True)
    for i, (name, turn, role, route) in enumerate(order(doc)):
        folder = out / "time" / f"{i:03}-{name}-{turn:02}-{role}"
        info = launch(exe, source, folder, route, doc["work"][name], "time", a.warmup, a.frames)
        require(info and info["device"] == doc["verify"][name][route]["device"], "Device changed")
        doc["runs"].append(dict(info, case=name, turn=turn, role=role, folder=str(folder.relative_to(out))))
        if i % 12 == 11:
            print("Measured", i + 1, flush=True)
    verified(exe, source)
    dump(out / "measurements.json", doc)
    summarize(out)


if __name__ == "__main__":
    main()
