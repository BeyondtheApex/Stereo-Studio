"""Exercise the existing controller against a transport-only host."""
import os
from pathlib import Path
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from control import Client


def check(reply, expected):
    if reply["result"] != expected:
        raise ValueError(reply)
    return reply


def exercise(channel):
    with Client(channel) as client:
        state = check(client.request("status"), "snapshot")
        epoch = state["epoch"]
        raw = client.message("style", epoch=epoch, style="warm")
        client.write(raw)
        changed = check(client.read(), "applied")
        if changed["status"]["style"] != "warm":
            raise ValueError(changed)
        client.write(raw)
        check(client.read(), "duplicate")
        client.write(b'{"op":false}\n')
        check(client.read(), "invalid")
        check(client.request("style", epoch=epoch + 1, style="silver"), "stale")
        check(client.request("pause"), "disabled")
        check(client.request("subscribe", intervalMs=5), "applied")
        pulse = check(client.read(), "snapshot")
        if pulse["id"] != 0:
            raise ValueError(pulse)
        before = pulse["status"]["sample"]["frame"]
        # Leave the worker with an unread subscription and disconnect.
        time.sleep(.5)
    with Client(channel) as client:
        latest = check(client.request("status"), "snapshot")["status"]
        if latest["sample"]["frame"] <= before + 1 or latest["style"] != "warm":
            raise ValueError(latest)
        check(client.request("subscribe", intervalMs=10), "applied")
        check(client.read(), "snapshot")
        check(client.request("unsubscribe"), "applied")
        check(client.request("style", style="natural"), "applied")


def main(exe):
    channel = f"control-test-{os.getpid()}"
    proc = subprocess.Popen([exe, channel], stdin=subprocess.PIPE)
    try:
        exercise(channel)
        proc.communicate(b"\n", timeout=5)
        if proc.returncode:
            raise RuntimeError(f"Control host failed with code {proc.returncode}")
    finally:
        if proc.poll() is None:
            proc.terminate()
            proc.wait(timeout=5)


if __name__ == "__main__":
    main(sys.argv[1])
