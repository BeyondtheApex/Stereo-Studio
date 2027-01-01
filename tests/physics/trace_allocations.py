"""Summarize diagnostic Vulkan API events between fixed-step markers.

Adjacent timestamp gaps include all intervening host work and tracing overhead.
They are not isolated driver durations. The final unclosed interval (including
teardown) and all startup events before the first real marker are omitted.
"""
import argparse
from collections import Counter
import csv
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools import api_dump

STAMP = re.compile(r"Time (\d+) us")
MEMORY = frozenset(("vkCreateBuffer", "vkDestroyBuffer", "vkGetBufferMemoryRequirements",
                    "vkGetBufferMemoryRequirements2", "vkAllocateMemory", "vkFreeMemory",
                    "vkBindBufferMemory", "vkBindBufferMemory2", "vkMapMemory", "vkUnmapMemory"))
PIPELINE = "vkCreateComputePipelines"


def compact_environment(folder, env):
    """Use a process-local layer configuration. Do not edit the user's loader settings."""
    folder=folder.resolve()
    folder.mkdir(parents=True,exist_ok=True)
    env=api_dump.configure(folder,env)
    trace=folder/"api.txt"
    config=folder/"vk_layer_settings.txt"
    settings={"file":"true","detailed":"false","flush":"false","timestamp":"true","log_filename":str(trace)}
    config.write_text("".join(f"lunarg_api_dump.{k} = {v}\n" for k,v in settings.items()),encoding="utf8")
    return dict(env,VK_INSTANCE_LAYERS="VK_LAYER_LUNARG_api_dump",VK_LAYER_SETTINGS_PATH=str(folder),
                VK_APIDUMP_LOG_FILENAME=str(trace),VK_APIDUMP_DETAILED="FALSE",
                VK_APIDUMP_TIMESTAMP="TRUE",VK_APIDUMP_FLUSH="FALSE")


def compact_events(lines):
    """Read entry times and return codes. The next call is not an exit timestamp."""
    source=iter(lines)
    for header in source:
        if not header.startswith("Thread "):
            if header.startswith("vk"):
                raise ValueError("Missing thread in Vulkan API dump")
            continue
        thread=int(header.split(",",1)[0].split()[1])
        stamp=STAMP.search(header)
        if not stamp:
            raise ValueError("Enable API dump timestamps")
        event=next(source,"")
        if not event.startswith("vk") or "(" not in event:
            raise ValueError("Require a complete compact API dump")
        yield thread,int(stamp.group(1)),event.partition("(")[0],event


def intervals(source, marker="vkGetDeviceQueue", skip=1):
    tick, stamp, start, last, previous = -skip, None, 0, 0, ""
    events, before, after = Counter(), Counter(), Counter()
    for number, line in enumerate(source, start=1):
        if line.startswith("Thread"):
            match = STAMP.search(line)
            stamp = int(match[1]) if match else None
        if not line.startswith("vk"):
            continue
        if stamp is None:
            raise ValueError(f"Missing API timestamp at line {number}")
        call = line.partition("(")[0]
        if call == marker:
            if tick > 0:
                yield dict(tick=tick, dt=stamp-start, allocations=events["vkAllocateMemory"],
                           binds=events["vkBindBufferMemory"]+events["vkBindBufferMemory2"],
                           frees=events["vkFreeMemory"], pipelines=events[PIPELINE],
                           memoryBefore=sum(before[k] for k in MEMORY), memoryAfter=sum(after[k] for k in MEMORY),
                           pipelineBefore=before[PIPELINE], pipelineAfter=after[PIPELINE])
            tick += 1
            events.clear()
            before.clear()
            after.clear()
            previous = ""
            start = stamp
        if tick > 0:
            if previous:
                if stamp < last:
                    raise ValueError(f"Out-of-order API timestamp at line {number}")
                before[call] += stamp-last
                after[previous] += stamp-last
            events[call] += 1
            last, previous = stamp, call
        stamp = None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("api", type=Path)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--marker", default="vkGetDeviceQueue")
    parser.add_argument("--skip", type=int, default=1, help="Queue lookups during initialization")
    parser.add_argument("--ticks", type=int, help="Assert the number of simulation markers")
    args = parser.parse_args()
    if args.skip < 0:
        parser.error("skip must be nonnegative")
    with args.api.open(encoding="utf-8-sig") as source:
        rows = list(intervals(source, args.marker, args.skip))
    if not rows or args.ticks is not None and len(rows)+1 != args.ticks:
        parser.error(f"Found {len(rows)} closed intervals, check marker and skip")
    out = args.out or args.api.with_name("allocations.csv")
    with out.open("x", encoding="utf-8", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    print(f"Recorded {len(rows)} intervals in {out}")


if __name__ == "__main__":
    main()
