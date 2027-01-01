"""Verify a hidden real desktop swapchain and both released mock XR layers."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from mock_run import test_environment
sys.path.insert(0, str(Path(__file__).resolve().parents[1]/"gpu"))
from check_timeline import confirm_presentations


def check_arrays(reference, released, tolerance):
    layer = 160 * 96 * 4
    frame = layer * 2
    if len(reference) != 8 * frame or len(released) != len(reference):
        raise ValueError("Expected eight complete XR image pairs")
    for offset in range(0, len(reference), frame):
        if reference[offset:offset+layer] == reference[offset+layer:offset+frame]:
            raise ValueError("Reference eye layers are indistinguishable")
        if offset and reference[offset-frame:offset] == reference[offset:offset+frame]:
            raise ValueError("Changing head pose produced a stale reference")
    if released == reference:
        return 0
    maximum = 0
    for i, (a, b) in enumerate(zip(reference, released)):
        error = abs(a-b)
        if error > (0 if i % 4 == 3 else tolerance):
            raise ValueError(f"XR output mismatch at pair {i//frame}, eye {i//layer%2}, "
                             f"pixel {i%layer//4}, channel {i%4}, expected {a}, got {b}")
        maximum = max(maximum, error)
    return maximum


def check_driver_intervals(output):
    # The mock predicts nine frames. The fourth suspends the desktop, releases
    # the acquired XR image without projection and still completes xrEndFrame.
    expected = []
    for frame in range(1, 10):
        expected.extend(("xrWaitFrame", "xrBeginFrame", "xrAcquireSwapchainImage",
                         "xrWaitSwapchainImage"))
        if frame != 4:
            expected.extend(("vkAcquireNextImageKHR", "render", "vkQueuePresentKHR"))
        expected.extend(("xrReleaseSwapchainImage", "xrEndFrame"))
        if frame == 4:
            expected.append("file")
    unlocked = {"xrWaitFrame", "xrWaitSwapchainImage", "vkAcquireNextImageKHR", "vkWaitForFences"}
    sites = []
    queues = set()
    durations = {}
    previous = 0
    global_sites = []
    for line in output.splitlines():
        kind, _, fields = line.partition(" ")
        if kind not in {"gpu_driver", "gpu_submit", "gpu_global"}:
            continue
        row = dict(field.split("=", 1) for field in fields.split() if "=" in field)
        queues.add(row["queue"])
        if kind == "gpu_global":
            global_sites.append(row["site"])
            if not 0 < int(row["begin_ns"]) <= int(row["locked_ns"]) <= int(row["end_ns"]):
                raise ValueError("Global queue lock outside device drain")
            continue
        if kind == "gpu_submit":
            if row["source"] != "render":
                continue
            counts = (row["waits"], row["signals"], row["result"])
            if counts == ("1", "2", "0"):
                site = "render"
            elif counts == ("0", "1", "0"):
                site = "file"
            else:
                raise ValueError("Wrong binary semaphores or engine timeline on submission")
            begin, end = int(row["submit_ns"]), int(row["return_ns"])
        else:
            site = row["site"]
            begin, end = int(row["begin_ns"]), int(row["end_ns"])
            if int(row["result"]) < 0 or row["has_result"] != "1":
                raise ValueError(f"Failed driver operation at {site}")
        locked = int(row["locked_ns"])
        if not (0 < begin <= end and begin >= previous):
            raise ValueError(f"Out-of-order host interval at {site}")
        if (site in unlocked and locked) or (site not in unlocked and not begin <= locked <= end):
            raise ValueError(f"Wrong queue mutex scope at {site}")
        previous = end
        if site!="vkWaitForFences":
            sites.append(site)
        entry = durations.setdefault(site, dict(count=0, lock_ns=0, call_ns=0, peak_ns=0))
        entry["count"] += 1
        entry["lock_ns"] += locked - begin if locked else 0
        entry["call_ns"] += end - (locked or begin)
        entry["peak_ns"] = max(entry["peak_ns"], end - begin)
    if len(global_sites) != 1 or "Device.cpp:" not in global_sites[0]:
        raise ValueError(f"Global waits outside device shutdown {global_sites}")
    confirm_presentations(output,durations.get("vkWaitForFences",{}).get("count",0))
    if len(queues) != 1 or sites != expected:
        raise ValueError(f"Unexpected queue, XR or WSI sequence {sites}")
    print("host_intervals=" + json.dumps(durations, sort_keys=True))


def run(native, cases, runtime):
    for fmt, interrupted in (("unorm", False), ("srgb", False), ("unorm", True)):
        with TemporaryDirectory(prefix="studio-xr-window-") as path:
            out = Path(path)
            env = test_environment(runtime, out, no_haptics=True)
            env["STUDIO_SUBMISSION_TRACE"] = "1"
            released = out / "released.rgba"
            env["STUDIO_TEST_XR_RELEASED"] = str(released)
            if fmt == "unorm":
                env["STUDIO_TEST_XR_UNORM"] = "1"
            if interrupted:
                env["STUDIO_TEST_XR_INTERRUPTED"] = "1"
            # Interrupted teardown intentionally emits diagnostics on stderr.
            # Mixing the two buffered streams can split a gpu_driver record.
            result = subprocess.run([str(native.resolve(strict=True)), str(cases.resolve(strict=True))],
                                    env=env, cwd=out, capture_output=True,
                                    timeout=64, text=True, errors="replace")
            print(result.stdout, result.stderr, sep="\n", end="")
            result.check_returncode()
            check_driver_intervals(result.stdout)
            if ("xr_interrupted owners=2 closed=1" in result.stdout) != interrupted:
                raise ValueError("Wrong OpenXR retirement mode")
            if ("xr_detached unrelated_pending=1" in result.stdout) == interrupted:
                raise ValueError("OpenXR detach used an unrelated submission")
            if "file_only=1 rejected_xr=1" not in result.stdout:
                raise ValueError("Missing independent camera or rejected projection")
            if "xr_format="+fmt not in result.stdout:
                raise ValueError("Wrong negotiated XR format")
            trace = [json.loads(line) for line in (out/"device.jsonl").read_text().splitlines()]
            completed = [e for e in trace if e["type"] == "frame"]
            times = [e["predictedDisplayNs"] for e in completed]
            if [e["frame"] for e in completed] != list(range(1, 10)) or times != sorted(set(times)):
                raise ValueError("Missing, stale or repeated XR frame during resize")
            # The sRGB write performs an inverse transfer and hardware encoding.
            # Allow one code value for that round trip. UNORM must match byte for byte.
            reference = (out/"offscreen.rgba").read_bytes()
            error = check_arrays(reference, released.read_bytes(), 0 if fmt == "unorm" else 1)
            print(f"xr_released=16 format={fmt} bytes={len(reference)} max_error={error}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native", type=Path, required=True)
    parser.add_argument("--cases", type=Path, required=True)
    parser.add_argument("--runtime", type=Path, required=True)
    run(**vars(parser.parse_args()))
