"""Compare two complete, detailed API dumps from the same rigid workload."""
import argparse
import json
from pathlib import Path
import re


def mapped(trace, index):
    """Report allocated bytes in mapped blocks, not mapped ranges or process memory."""
    live = {}
    blocks = []
    for event in trace.read_text(encoding="utf8").split("\nThread "):
        lines = event.splitlines()
        if len(lines) < 2:
            continue
        header = lines[1]
        command = header.partition("(")[0]
        if command.startswith(("vkMapMemory2", "vkBindBufferMemory2")):
            raise ValueError(f"Unhandled memory API {command}")
        if command not in ("vkAllocateMemory", "vkMapMemory", "vkFreeMemory", "vkBindBufferMemory"):
            continue
        if command != "vkFreeMemory" and "VK_SUCCESS" not in header:
            raise ValueError(f"Unsuccessful memory call in {trace}: {header}")
        fields = dict(re.findall(r"^\s*(\w+):[^\n]*? = ([A-Z0-9]+)", event, flags=re.M))
        device = fields["device"]
        if command == "vkAllocateMemory":
            key = device, fields["pMemory"]
            if key in live:
                raise ValueError("Memory handle reused before release")
            row = dict(size=int(fields["allocationSize"]), mapped=False, binds=0)
            live[key] = row
            if int(fields["memoryTypeIndex"]) == index:
                blocks.append(row)
        elif command == "vkFreeMemory":
            if fields["memory"] not in ("NULL", "0"):
                del live[device, fields["memory"]]
        else:
            row = live[device, fields["memory"]]
            if command == "vkMapMemory":
                row["mapped"] = True
            else:
                row["binds"] += 1
    if live or not blocks or not any(row["mapped"] for row in blocks):
        raise ValueError(f"Incomplete dump or invalid memory type {index} in {trace}")
    return dict(allocations=len(blocks), binds=sum(row["binds"] for row in blocks),
                mappedBytes=sum(row["size"] for row in blocks if row["mapped"]), blocks=blocks)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("--memory-type", type=int, required=True)
    args = parser.parse_args()
    a, c = (mapped(p, args.memory_type) for p in (args.before, args.after))
    print(json.dumps(dict(memoryType=args.memory_type, before=a, after=c), indent=2))
    if not a["binds"] or c["binds"] != a["binds"]:
        raise ValueError("Buffer binding workload changed")
    if c["allocations"] > a["allocations"] or c["mappedBytes"] >= a["mappedBytes"]:
        raise ValueError("Expected fewer mapped bytes without additional allocations")


if __name__ == "__main__":
    main()
