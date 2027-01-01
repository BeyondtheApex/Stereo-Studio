"""Exercise native startup, window ownership, SDL events and same-world presentation."""
import argparse
from collections import Counter
import csv
import ctypes as api
from ctypes import wintypes as win
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import uuid

from check import HERE, ROOT, invoke, record, require, startup
from control import Client


def bind(name, result, *arguments):
    proc = getattr(api.windll.user32, name)
    proc.argtypes, proc.restype = arguments, result
    return proc


def interact(proc, ipc):
    event = api.WINFUNCTYPE(win.BOOL, win.HWND, win.LPARAM)
    enum = bind("EnumWindows", win.BOOL, event, win.LPARAM)
    process = bind("GetWindowThreadProcessId", win.DWORD, win.HWND, api.POINTER(win.DWORD))
    title = bind("GetWindowTextW", api.c_int, win.HWND, win.LPWSTR, api.c_int)
    visible = bind("IsWindowVisible", win.BOOL, win.HWND)
    post = bind("PostMessageW", win.BOOL, win.HWND, win.UINT, win.WPARAM, win.LPARAM)
    resize = bind("SetWindowPos", win.BOOL, win.HWND, win.HWND, api.c_int, api.c_int,
                  api.c_int, api.c_int, win.UINT)

    def handles():
        windows = {}

        @event
        def add(handle, _):
            owner = win.DWORD()
            process(handle, api.byref(owner))
            if owner.value == proc.pid:
                name = api.create_unicode_buffer(128)
                title(handle, name, len(name))
                if name.value in ("Studio first", "Studio second"):
                    windows[name.value] = handle
            return True

        require(enum(add, 0), "Could not enumerate host windows")
        return windows

    with Client(ipc, timeout=25) as client:
        def frame():
            return client.request("status")["status"].get("sample", {}).get("frame", -1)

        def through(target):
            until = time.monotonic()+7
            while time.monotonic() < until:
                now = frame()
                if now >= target:
                    return now
            raise AssertionError(f"No progress towards frame {target}")

        observed = [through(4)]
        both = handles()
        require(set(both) == {"Studio first", "Studio second"} and
                not any(visible(h) for h in both.values()), both)
        # Restrict all control to our own two hidden test windows.
        for name in ("Studio first", "Studio second"):
            require(resize(both[name], None, 0, 0, 447, 282,
                           0x2 | 0x4 | 0x10 | 0x4000), f"Failed resizing {name}")
            observed.append(through(observed[-1]+9))
        # Close the *first registered*, required endpoint. A stale close or
        # input event for this endpoint must never close its neighbor.
        require(post(both["Studio second"], 0x10, 0, 0), "Cannot request close")
        until = time.monotonic()+7
        while time.monotonic() < until and "Studio second" in handles():
            through(observed[-1]+1)
        remaining = handles()
        require(remaining == {"Studio first": both["Studio first"]}, remaining)
        observed.append(through(frame()+8))
    return observed


def reject_bad(host, request):
    base = json.loads(request.read_bytes())
    a, b = base["surfaces"]["windows"]
    proof = []

    def reject(windows, reason=None, extra=None, projection=None, value=True):
        candidate = request.with_name("invalid.json")
        surfaces = {"windows": windows}
        if projection is not None:
            surfaces["projectionTarget"] = projection
        data = base | {"surfaces": surfaces}
        if extra:
            data["options"] = data["options"] | {extra: {"cli": value}}
        candidate.write_text(json.dumps(data), encoding="utf8")
        out = invoke(host, "--check", candidate, cwd=request.parent, code=1, reason=reason)
        proof.append(out.splitlines()[-1])
        candidate.unlink()

    reject([a], "Missing host target")
    reject([a, a], "duplicate host target")
    reject([a, b | {"target":"not-a-device"}], "matching output")
    reject([a, b | {"target":"pair"}], "matching output")
    reject([a, b | {"width":63}])
    reject([a, b | {"height":8193}])
    reject([a, b | {"input":1}])
    reject([a, b | {"title":"x\0y"}])
    reject([a, b | {"callback":"none"}])
    reject([a, b], "matching output", projection="pair")
    reject([a, b], "conflicts", extra="--headless")
    reject([a, b], "conflicts", extra="--xr")
    reject([a, b], "Missing value for --window", extra="--window")
    reject([a, b], "conflicts", extra="--window", value="320x180")
    reject([a, b], "conflicts", extra="--no-vsync")
    return proof

def verify(folder, events, failures):
    text = (folder/"host.log").read_text(encoding="utf8")
    require("Vulkan errors=0 warnings=0" in text and "rendered=240 presented=240" in text, text[-1300:])
    def messages(kind):
        return [json.loads(line[len(kind)+1:]) for line in text.splitlines() if line.startswith(kind+" ")]

    host = record(text, "launch_host")
    before = messages("host_window")
    after = messages("host_closed")
    require([w["target"] for w in before] == ["auxiliary", "desktop"] and
            [w["requested"] for w in before] == [[352, 198], [320, 180]] and
            [w["optional"] for w in before] == [False, True] and
            [w["input"] for w in before] == [False, True] and
            len({w["id"] for w in before}) == 2 and len(after) == 2, before)
    for w, end in zip(before, after, strict=True):
        require(w["id"] == end["id"] and w["hidden"] and w["chains"] == 1 and
                end["chains"] >= 2 and w["extent"] != end["extent"] and w["images"] and
                end["presented"] and end["presented"] <= end["submitted"], (w, end))
    require(events[2] < after[0]["submitted"] <= events[3] < after[1]["submitted"] <= 240,
            (events, after))
    calls = [dict(s.split("=",1) for s in row.split()[1:]) for row in text.splitlines()
             if row.startswith("gpu_submit ") and " source=render " in row]
    data = list(csv.DictReader((folder/"run/frames.csv").read_text(encoding="utf8").splitlines()))
    require(len(calls) == len(data) == 240, (len(calls), len(data)))
    counts = Counter()
    for i, (call, row) in enumerate(zip(calls, data, strict=True)):
        signals = int(call["signals"])
        require(int(row["frame"]) == i and int(row["version"]) == int(call["version"]) == (1 << 40)+i
                and int(call["result"]) == 0 and signals in (1,2,3), (i, call, row))
        require(i < events[3] or signals < 3, "Stale second endpoint after close")
        counts[signals] += 1
    require(counts[3] and counts[2] and sum((s-1)*n for s,n in counts.items()) ==
            sum(w["submitted"] for w in after), (counts, after))
    proof = dict(request=host, startup=startup(text,(320,180)), registration=before, retirement=after, through=events, signals=counts,
                 rejected=failures, frames=len(data), ticks=[data[0]["tick"], data[-1]["tick"]])
    (folder/"verified.json").write_text(json.dumps(proof, indent=2), encoding="utf8")
    print("Single-submit player", counts, "through", events, "rejected", len(failures), "retired", after)


def run(args, folder):
    project = folder/"project"
    project.mkdir()
    entry = project/"windows.ts"
    shutil.copy2(HERE/"windows.ts", entry)
    out = folder/"run"
    ipc = "surfaces-"+uuid.uuid4().hex
    invoke(args.node, ROOT/"tools/launcher/launch.mjs", entry, "--bin", args.host.parent,
           "--asset", "pair="+str(args.pair), "--set", "--ipc="+ipc, "--prepare", "--out", out, cwd=folder)
    request = out/"launch.json"
    failures = reject_bad(args.host, request)
    entry.unlink()
    env = dict(os.environ, STUDIO_SUBMISSION_TRACE="1", VK_LAYER_VALIDATE_SYNC="1")
    log = folder/"host.log"
    try:
        with log.open("wb") as sink, subprocess.Popen([args.host, request], cwd=folder, env=env,
                                                     stdout=sink, stderr=subprocess.STDOUT) as proc:
            try:
                events = interact(proc, ipc)
                require(proc.wait(timeout=35) == 0, "Player failed")
            finally:
                if proc.poll() is None:
                    try:
                        proc.wait(timeout=4)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                print("Host result", proc.poll())
        verify(folder, events, failures)
    except BaseException:
        print(log.read_text(encoding="utf8", errors="replace")[-1450:])
        raise


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--node", default="node")
    for name in ("host","pair"):
        parser.add_argument("--"+name, type=lambda x: Path(x).resolve(strict=True), required=True)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    if args.out:
        args.out.mkdir(parents=True)
        run(args, args.out.resolve())
    else:
        with tempfile.TemporaryDirectory() as folder:
            run(args, Path(folder))
