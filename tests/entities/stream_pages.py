"""Count Vulkan memory pages separately from buffer sizes and OS working sets."""
import argparse
from pathlib import Path
import re

from stream_scale import checks, compact_environment, runtime, sample, w, write

FIELDS = re.compile(r"\s+(\w+):\s+\S+\s+=\s+(\w+)")
CALLS = ("vkAllocateMemory", "vkFreeMemory", "vkMapMemory", "vkUnmapMemory")


def events(path):
    with path.open(encoding="utf8", errors="replace") as src:
        for line in src:
            if not line.startswith("vk"):
                continue
            call = line.partition("(")[0]
            if call == "vkCmdDispatch":
                yield call, {}
            elif call in CALLS:
                fields = {}
                for prop in src:
                    if not prop.strip():
                        break
                    if match := FIELDS.match(prop):
                        fields[match[1]] = match[2]
                yield call, fields


def trace(path):
    active, pages = {}, []
    frames = 0
    snapshots = {}
    peak = dict(allocations=0, bytes=0, mapped_bytes=0)

    def totals():
        return dict(allocations=len(active), bytes=sum(p["bytes"] for p in active.values()),
                    mapped_bytes=sum(p["bytes"] for p in active.values() if p["mapped"]))

    for call, fields in events(path):
        if call == "vkCmdDispatch":
            if frames in (0, 1023):
                snapshots[str(frames)] = totals()
            frames += 1
            continue
        if call == "vkAllocateMemory":
            handle = fields["pMemory"]
            w.require(handle not in active, "Repeated live allocation")
            active[handle] = dict(bytes=int(fields["allocationSize"]), memoryType=int(fields["memoryTypeIndex"]),
                                  start=frames, mapped=False, mappings=[])
            pages.append(active[handle])
        else:
            handle = fields["memory"]
            page = active[handle]
            if call == "vkFreeMemory":
                page["end"] = frames
                if page["mapped"]:
                    page["mappings"][-1].append(frames)
                    page["freedWhileMapped"] = True
                    page["mapped"] = False
                del active[handle]
            elif call == "vkMapMemory":
                w.require(not page["mapped"] and fields["offset"] == "0" and
                          int(fields["size"]) in (page["bytes"], 2**64-1), "Expected full page mapping")
                page["mappings"].append([frames])
                page["mapped"] = True
            else:
                w.require(page["mapped"], "Unmapped an inactive page")
                page["mappings"][-1].append(frames)
                page["mapped"] = False
        for key, value in totals().items():
            peak[key] = max(peak[key], value)
    w.require(frames == 1024 and not active and pages, "Missing dispatches or leaked allocations")
    return dict(trace=w.sha(path), allocations=len(pages), peak=peak, frames=snapshots, pages=pages)


def exercise(out, base, candidate, inputs):
    out.mkdir(parents=True)
    frozen = w.validate(inputs)
    for side, player in (("base", base), ("candidate", candidate)):
        folder = out / (side + "-api")
        env = compact_environment(folder, runtime("time"))
        settings = folder / "vk_layer_settings.txt"
        settings.write_text(settings.read_text().replace("detailed = false", "detailed = true"))
        env["VK_APIDUMP_DETAILED"] = "TRUE"
        binary = checks(player)
        identity, row = sample(player, inputs, frozen, out / side, case="cast-16", frame_count=1024,
                               size="1920x1080", shadow=1024, env=env)
        w.require(binary == checks(player) and frozen == w.validate(inputs), "Inputs replaced")
        write(out / (side + ".json"), dict(work=identity, observation=row, binary=binary, inputs=w.identity(frozen)))


def summarize(out):
    work, report = None, {}
    for side in ("base", "candidate"):
        record = w.read(out / (side + ".json"))
        identity = dict(work=record["work"], common=record["binary"]["common"],
                        module=record["binary"]["module"], inputs=record["inputs"])
        if work is None:
            work = identity
        w.require(identity == work and all(w.sha(out / side / f) == digest for f, digest
                  in record["observation"]["files"].items()), "Work changed")
        entry = report[side] = trace(out / (side + "-api/api.txt"))
        entry.update(binary=record["binary"]["exe"], inputs=record["inputs"], result=w.sha(out / (side + ".json")))
        print(side, entry["peak"], entry["frames"])
    w.require(report["base"]["binary"] != report["candidate"]["binary"], "Identical executables")
    w.require(report["candidate"]["peak"]["bytes"] <= report["base"]["peak"]["bytes"]
              and report["candidate"]["allocations"] < report["base"]["allocations"],
              "Unexpected device allocation cost")
    write(out / "pages.json", report)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--summarize", action="store_true")
    for name in ("base", "candidate", "inputs"):
        parser.add_argument("--" + name, type=Path)
    args = parser.parse_args()
    target = args.out.resolve()
    if not args.summarize:
        exercise(target, args.base.resolve(), args.candidate.resolve(), args.inputs.resolve())
    summarize(target)
