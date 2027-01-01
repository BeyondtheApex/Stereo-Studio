"""Compare retired timestamp collection across mask widths, keeping all three frame slots."""
import argparse
import json
from pathlib import Path
import re
from statistics import median
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "gpu"))
from paired import calls, compare, digest, dump, execute, quantiles, require, samples, schedule

FIELDS = ("owner_cycles", "wall_ms", "gpu_ms", "frame_ms")
INTERVAL = re.compile(r"^timestamp_samples=(\d+) owner_cycles=(\d+) wall_ms=(\S+)$", re.M)


def checked(inputs, baseline, candidate):
    evidence = json.loads((inputs / "results.json").read_bytes())
    binaries = dict(base=digest(baseline), candidate=digest(candidate))
    require(binaries == dict(base=evidence["reference"], candidate=evidence["binary"]),
            "Different binaries from the clock verification")
    files = {}
    for mask, pair in evidence["checks"].items():
        require(set(pair) == {"prior", "current", "validation"} and
                all(x["stamps"] >= 63 and not x["invalid"] for x in pair.values()),
                "Failed or missing timestamp proof", mask)
        path = inputs / mask / "inputs"
        files[mask] = {p.relative_to(path).as_posix(): digest(p) for p in sorted(path.rglob("*")) if p.is_file()}
        plan = json.loads((path / "LargeDirect.ir.json").read_bytes())
        require(plan["steps"][-1]["mask"] == int(mask), "Wrong view mask")
    require({"0", "1"} <= set(files), "Missing one-view controls")
    return dict(binaries=binaries, masks=list(files), files=files, proof=digest(inputs / "results.json"))


def metrics(folder, warmup, frames):
    text = (folder / "run.log").read_text(encoding="utf8")
    device, = [s for s in text.splitlines() if s.startswith("device=")]
    traffic, = [s for s in text.splitlines() if s.startswith("flow ")]
    (n, cycles, wall), = INTERVAL.findall(text)
    require(int(n) == frames and int(cycles) > 0 and float(wall) > 0 and
            f"frames={warmup+frames} " in traffic and " reads=0" in traffic, "Invalid host interval")
    rows = samples(folder, warmup, frames)
    require(all(0 <= r["gpu_ms"] < 120000 for r in rows), "Impossible device interval")
    values = quantiles(rows, ("gpu_ms", "frame_ms"))
    for k,v in (("wall_ms", float(wall)), ("owner_cycles", int(cycles))):
        values[k] = {"mean": v / frames}
    return dict(device=device, traffic=traffic, metrics=values, log=digest(folder / "run.log"),
                csv=digest(folder / "samples.csv"))


def audit(folder, mask, key, frames):
    counts = calls(folder)
    # A portable scalar pair is contiguous. Multiview slots are physically
    # separated on both versions, and only the new read skips all padding.
    reads = 2 if int(mask) > 1 and key == "candidate" else 1
    for name, factor in (("vkGetQueryPoolResults", reads), ("vkCmdWriteTimestamp2", 2),
                         ("vkCmdResetQueryPool", 1), ("vkQueueSubmit2", 1), ("vkCmdDraw", 1),
                         ("vkCmdCopyImageToBuffer", 0), ("vkQueueWaitIdle", 0)):
        require(counts[name] == factor * frames, "Changed work", mask, key, name, counts[name])
    return counts


def order(evidence):
    return schedule([(mask, "base", "candidate") for mask in evidence["masks"]], evidence["pairs"])


def summarize(out):
    doc = json.loads((out / "measurements.json").read_bytes())
    expected = {}
    for run, item in zip(doc["runs"], order(doc), strict=True):
        mask, turn, role, key = item
        require(item == (run["case"], run["turn"], run["role"], run["key"]), "Unbalanced order")
        values = metrics(out / run["folder"], doc["warmup"], doc["frames"])
        require(all(run[k] == value for k, value in values.items()), "Changed measurement")
        require(expected.setdefault(mask, values["traffic"]) == values["traffic"] and
                values["device"] == doc["device"], "Device or workload changed")
    details = compare(doc["runs"], FIELDS[:2], ("mean",))
    for mask, extra in compare(doc["runs"], FIELDS[2:]).items():
        details[mask].update(extra)
        for name in FIELDS[:2]:
            values = {role: [r["metrics"][name]["mean"] for r in doc["runs"]
                             if r["role"] == role and r["case"] == mask] for role in ("base","repeat","candidate")}
            m = details[mask][name+"_mean"]
            m["twin"] = median(a-b for a,b in zip(values["candidate"], values["repeat"], strict=True))
        print(mask, details[mask]["owner_cycles_mean"], details[mask]["wall_ms_mean"])
    dump(out / "summary.json", dict(processes=len(doc["runs"]), frames=doc["frames"]*len(doc["runs"]),
                                    comparisons=details))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for key in ("baseline", "exe", "inputs", "verified", "out"):
        p.add_argument("--"+key, type=Path, required=key=="out")
    mode = p.add_mutually_exclusive_group(required=True)
    for key in ("api", "measure", "summarize"):
        mode.add_argument("--"+key, action="store_true")
    p.add_argument("--warmup", type=int, default=120)
    p.add_argument("--frames", type=int, default=600)
    p.add_argument("--pairs", type=int, default=6)
    args = p.parse_args()
    out = args.out.resolve()
    if args.summarize:
        summarize(out)
        return
    if not (args.baseline and args.exe and args.inputs and (args.api or args.verified)):
        p.error("Need --baseline, --exe and --inputs, plus --verified for --measure")
    binaries = dict(base=args.baseline.resolve(strict=True), candidate=args.exe.resolve(strict=True))
    inputs = args.inputs.resolve(strict=True)
    data = checked(inputs, *binaries.values())
    out.mkdir(parents=True)
    if args.api:
        data["counts"] = {}
        for mask in data["masks"]:
            counts = data["counts"][mask] = {}
            for key,exe in binaries.items():
                folder = out / mask / key
                execute([exe, inputs/mask/"inputs", "sparse", "direct", "cost", folder, "6", "12"], folder, "api")
                values = metrics(folder, 6, 12)
                require(data.setdefault("device", values["device"]) == values["device"], "Changed device")
                counts[key] = audit(folder, mask, key, 18)
            print("Verified", mask, flush=True)
        dump(out / "verification.json", data)
        return
    verified = args.verified.resolve(strict=True)
    prior = json.loads((verified / "verification.json").read_bytes())
    require(all(data[k] == prior[k] for k in data), "Verified inputs changed")
    for mask in data["masks"]:
        for key in binaries:
            require(audit(verified / mask / key, mask, key, 18) == prior["counts"][mask][key], "API trace changed")
    require(args.pairs >= 6 and not args.pairs % 6 and args.warmup >= 15 and args.frames >= 120, "Short run")
    data.update(pairs=args.pairs, warmup=args.warmup, frames=args.frames, device=prior["device"], runs=[],
                verification=digest(verified / "verification.json"))
    for i, (mask, turn, role, key) in enumerate(order(data)):
        folder = out / f"{i:03}-{mask}-{turn}-{role}"
        execute([binaries[key], inputs/mask/"inputs", "sparse", "direct", "cost", folder,
                 str(args.warmup), str(args.frames)], folder, "time")
        entry = metrics(folder, args.warmup, args.frames)
        require(entry["device"] == data["device"], "Changed device")
        data["runs"].append(dict(entry, case=mask, turn=turn, role=role, key=key, folder=folder.name))
        if (i+1) % 18 == 0:
            print("Measured", i+1, flush=True)
    require(all(data[k] == v for k,v in checked(inputs, *binaries.values()).items()), "Inputs changed during sampling")
    dump(out / "measurements.json", data)
    summarize(out)


if __name__ == "__main__":
    main()
