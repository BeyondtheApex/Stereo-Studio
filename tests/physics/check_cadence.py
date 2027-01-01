"""Re-audit real native cadence recordings, including damaged evidence."""
from __future__ import annotations

import csv
from pathlib import Path
import subprocess
import sys
import tempfile

from cadence import ROOT, audit, require
from trace_allocations import intervals


def check_trace():
    # One startup query, then three ticks including teardown in the last one.
    names = ("vkGetDeviceQueue", "vkAllocateMemory", "vkGetDeviceQueue", "vkAllocateMemory",
             "vkBindBufferMemory", "vkCreateComputePipelines", "vkGetDeviceQueue", "vkFreeMemory",
             "vkGetDeviceQueue", "vkFreeMemory")
    events = [f"Thread 0, Frame 0, Time {i*10} us:\n{call}()\n" for i, call in enumerate(names)]
    first, second = intervals("".join(events).splitlines())
    require(first["tick"] == 1 and first["dt"] == 40 and first["allocations"] == 1 and
            first["binds"] == first["pipelines"] == 1 and first["memoryAfter"] == 20 and
            first["pipelineBefore"] == 10 and second["tick"] == 2 and second["frees"] == 1 and
            not second["allocations"], "Incorrect API marker accounting")


def check(exe: Path, out: Path):
    count = 17
    signatures = set()
    for mode in ("direct", "frozen", "reuse"):
        path = out / f"{mode}.csv"
        subprocess.run([str(exe), "--cadence-" + mode, str(count), str(path), "--profile"],
                       cwd=ROOT, check=True, timeout=60)
        result = audit(path, count, mode != "direct", True, reuse=mode == "reuse")
        signatures.add((result["digest"], result["sourceBytes"]))
        expected = {"direct": (0, 0), "frozen": (50, 40), "reuse": (3, 0)}
        require((result["allocationsTotal"], result["allocationsTimed"]) == expected[mode],
                f"Unexpected allocation counts {mode}")
    require(len(signatures) == 1, "Delivery changed with retention policy")

    path = out / "reuse.csv"
    with path.open(newline="", encoding="utf-8") as stream:
        data = list(csv.DictReader(stream))
    for frame, field, value, reason in (
        (15, "delivered_tick", "0", "Lost or late"),
        (12, "pending", "2", "Lost or late"),
        (12, "pinned", "1", "Wrong ownership"),
        (18, "copy_bytes", "0", "Wrong ownership"),
        (15, "resident_bytes", "0", "Wrong ownership"),
        (15, "idle_bytes", "0", "Wrong allocation"),
        (18, "allocations", "1", "Wrong allocation"),
        (15, "validation_bytes", "0", "Unexpected commands"),
        (15, "delivered_y_bits", "0", "Incorrect output"),
        (60, "gpu_us", "nan", "Bad clocks"),
        (60, "sdk_timed", "9999", "Unexpected diagnostic"),
        (60, "sdk_device_bytes", "0", "Invalid storage"),
    ):
        original = data[frame][field]
        data[frame][field] = value
        with path.open("w", newline="", encoding="utf-8") as stream:
            writer = csv.DictWriter(stream, fieldnames=list(data[0]))
            writer.writeheader()
            writer.writerows(data)
        data[frame][field] = original
        try:
            audit(path, count, True, True, reuse=True)
        except ValueError as error:
            require(reason in str(error), f"Unexpected rejection for {field} {error}")
        else:
            raise AssertionError(f"Accepted invalid {field}")


if __name__ == "__main__":
    check_trace()
    with tempfile.TemporaryDirectory(prefix="studio-cadence-") as directory:
        check(Path(sys.argv[1]).resolve(), Path(directory))
