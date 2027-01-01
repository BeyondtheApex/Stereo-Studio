"""Control a running --ipc CHANNEL player over a local Windows byte pipe."""
import argparse
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import re
import time


def bindings():
    if os.name != "nt":
        raise OSError("The native player uses Windows named pipes")
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    dword, pointer, handle = wintypes.DWORD, ctypes.c_void_p, wintypes.HANDLE
    kernel.CreateFileW.argtypes = [wintypes.LPCWSTR, dword, dword, pointer, dword, dword, handle]
    kernel.CreateFileW.restype = handle
    kernel.PeekNamedPipe.argtypes = [handle, pointer, dword, pointer, ctypes.POINTER(dword), pointer]
    kernel.PeekNamedPipe.restype = wintypes.BOOL
    kernel.CloseHandle.argtypes = [handle]
    kernel.CloseHandle.restype = wintypes.BOOL
    return kernel


def contract():
    schema = Path(__file__).resolve().parents[1] / "contracts/generated/studio.schema.json"
    return json.loads(schema.read_text(encoding="utf-8"))["$defs"]


class Client:
    """One ordered session. Keep the connection open for a live input lease."""
    def __init__(self, channel, timeout=5.0):
        if not re.fullmatch(r"[a-zA-Z0-9_-]{1,64}", channel):
            raise ValueError("Invalid IPC channel")
        defs = contract()
        self.version = defs["RuntimeCommand"]["properties"]["version"]["const"]
        self.width = defs["RuntimeWords"]["maxItems"]
        self.kernel = bindings()
        self.buffer = bytearray()
        self.timeout = timeout
        self.sequence = 0
        name = r"\\.\pipe\stereo-studio." + channel
        deadline = time.monotonic() + timeout
        # FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE, OPEN_EXISTING.
        # SQOS identification only. The server cannot impersonate this client.
        while True:
            h = self.kernel.CreateFileW(name, 0x100003, 0, None, 3, 0x110000, None)
            if h != wintypes.HANDLE(-1).value:
                break
            code = ctypes.get_last_error()
            if code not in (2, 231) or time.monotonic() >= deadline:
                raise ctypes.WinError(code)
            time.sleep(.005)
        import msvcrt
        self.handle = h
        try:
            self.fd = msvcrt.open_osfhandle(h, os.O_BINARY | os.O_RDWR | os.O_NOINHERIT)
        except BaseException:
            self.kernel.CloseHandle(h)
            raise

    def close(self):
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None

    def __enter__(self):
        return self

    def __exit__(self, *args):
        self.close()

    def write(self, raw):
        while raw:
            size = os.write(self.fd, raw)
            if not size:
                raise EOFError("Player closed the channel")
            raw = raw[size:]

    def read(self, timeout=None):
        until = time.monotonic() + (self.timeout if timeout is None else timeout)
        available = wintypes.DWORD()
        while b"\n" not in self.buffer:
            if time.monotonic() >= until:
                raise TimeoutError("No reply from player")
            if not self.kernel.PeekNamedPipe(self.handle, None, 0, None, ctypes.byref(available), None):
                raise ctypes.WinError(ctypes.get_last_error())
            if not available.value:
                time.sleep(.001)
                continue
            data = os.read(self.fd, min(available.value, 16384))
            if not data:
                raise EOFError("Player closed the channel")
            self.buffer.extend(data)
            if len(self.buffer) > 65536:
                raise ValueError("Oversize telemetry reply")
        line, _, self.buffer = self.buffer.partition(b"\n")
        response = json.loads(line)
        if response["version"] != self.version:
            raise ValueError("Unexpected player protocol version")
        return response

    def sources(self):
        """Discover registered endpoints without assuming platform-specific ids."""
        status = self.request("status")
        if status["result"] != "snapshot":
            raise ValueError(status)
        return [self.request("source", source=i)["source"]
                for i in range(1, status["status"]["sourceCount"]+1)]

    def ports(self):
        """Discover public ports in one epoch. Discard the list on reload."""
        response = self.request("status")
        if response["result"] != "snapshot":
            raise ValueError(response)
        epoch = response["epoch"]
        count = response["status"].get("bus", {}).get("ports", 0)
        ports = {}
        for slot in range(1, count + 1):
            result = self.request("port", epoch=epoch, port=slot)
            if result["result"] != "snapshot":
                raise ValueError(result)
            info = result["port"]
            ports[info["name"]] = info
        return epoch, ports

    def send(self, epoch, port, payload, *, entity=None, ttl_ms=1000):
        """Send exactly one short row. A queued ticket needs a later receipt."""
        if (not isinstance(payload, (bytes, bytearray)) or len(payload) != port["stride"]
                or len(payload) > self.width * 4 or not port["writable"]):
            raise ValueError("Expected one writable data row of the advertised length")
        data = payload.ljust(self.width * 4, b"\0")
        value = {"words": [int.from_bytes(data[i:i+4], "little") for i in range(0, len(data), 4)]}
        if entity is not None:
            value["entity"] = list(entity)
        return self.request("send", epoch=epoch, port=port["port"], ttlMs=ttl_ms, value=value)

    def receipt(self, epoch, ticket):
        return self.request("receipt", epoch=epoch, ticket=ticket)

    def message(self, op, **values):
        self.sequence += 1
        data = dict(values, version=self.version, id=self.sequence, op=op)
        return json.dumps(data, allow_nan=False, separators=(",", ":")).encode() + b"\n"

    def request(self, op, **values):
        data = self.message(op, **values)
        if len(data) > 1025:
            raise ValueError("Oversize command")
        self.write(data)
        while True:
            result = self.read()
            if not result["id"] and result["result"] in ("snapshot", "stale", "disabled"):
                continue  # Unsolicited sample or a terminal pulse after epoch change.
            if result["id"] != self.sequence and result["result"] != "invalid":
                raise ValueError("Out-of-order IPC reply")
            return result


def main():
    defs = contract()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("channel")
    parser.add_argument("op", choices=defs["RuntimeOp"]["enum"], nargs="?", default="status")
    parser.add_argument("value", nargs="?", help="View, style or positive source index")
    parser.add_argument("--epoch", type=int)
    parser.add_argument("--interval-ms", type=int, default=100)
    parser.add_argument("--count", type=int, default=0, help="Subscription samples, zero until interrupted")
    args = parser.parse_args()
    fields = {}
    if args.op in ("view", "style"):
        choices = defs["Runtime" + args.op.title()]["enum"]
        if args.value not in choices:
            parser.error("Expected " + " | ".join(choices))
        fields[args.op] = args.value
    elif args.op == "port":
        if not args.epoch or not args.value or not args.value.isdecimal() or int(args.value) < 1:
            parser.error("Expected a positive port index and --epoch")
        fields["port"] = int(args.value)
    elif args.op == "source":
        if not args.value or not args.value.isdecimal() or int(args.value) < 1:
            parser.error("Expected a positive source index")
        fields["source"] = int(args.value)
    elif args.value is not None:
        parser.error("Unexpected value")
    if args.op in ("camera", "pose", "claim", "release", "send", "receipt"):
        parser.error("Use Client.request() in a persistent session for input control")
    if args.epoch is not None:
        fields["epoch"] = args.epoch
    if args.op == "subscribe":
        fields["intervalMs"] = args.interval_ms
    with Client(args.channel) as client:
        response = client.request(args.op, **fields)
        print(json.dumps(response), flush=True)
        if response["result"] not in ("snapshot", "queued", "applied"):
            return 1
        if args.op == "subscribe":
            count = 0
            while not args.count or count < args.count:
                print(json.dumps(client.read(5 + args.interval_ms / 1000)), flush=True)
                count += 1
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except KeyboardInterrupt:
        pass
    except (OSError, ValueError, EOFError) as error:
        raise SystemExit(str(error)) from error
