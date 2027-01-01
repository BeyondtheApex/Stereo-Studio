"""Only pass the three Vulkan references between our two test children."""
from contextlib import ExitStack, contextmanager
import ctypes as c
from ctypes import wintypes as w
from subprocess import PIPE, Popen, STARTUPINFO
import sys

kernel = c.WinDLL("kernel32", use_last_error=True)
kernel.GetCurrentProcess.restype = w.HANDLE
kernel.OpenProcess.argtypes = w.DWORD, w.BOOL, w.DWORD
kernel.OpenProcess.restype = w.HANDLE
kernel.CloseHandle.argtypes = [w.HANDLE]
kernel.DuplicateHandle.argtypes = (w.HANDLE, w.HANDLE, w.HANDLE, c.POINTER(w.HANDLE),
                                   w.DWORD, w.BOOL, w.DWORD)


@contextmanager
def inherited(child, values):
    if len(values) != 3 or child.poll() is not None:
        raise ValueError("Expected one buffer and two timeline references from the live test peer")
    with ExitStack() as handles:
        source = kernel.OpenProcess(0x40, False, child.pid)  # PROCESS_DUP_HANDLE
        if not source:
            raise c.WinError(c.get_last_error())
        handles.callback(kernel.CloseHandle, source)
        local = []
        for handle in values:
            copy = w.HANDLE()
            if not kernel.DuplicateHandle(source, handle, kernel.GetCurrentProcess(),
                                          c.byref(copy), 0, True, 2):  # DUPLICATE_SAME_ACCESS
                raise c.WinError(c.get_last_error())
            handles.callback(kernel.CloseHandle, copy)
            local.append(copy.value)
        yield local


def start(stack, command, **kwargs):
    child = stack.enter_context(Popen(command, stdin=PIPE, stdout=PIPE, close_fds=True, **kwargs))

    def cleanup():
        if child.poll() is None:
            child.kill()
            child.wait()

    stack.callback(cleanup)
    return child


def line(child, prefix):
    for data in child.stdout:
        if data.startswith(prefix):
            return data[len(prefix):].strip()
        print(data.decode(errors="replace").strip())
    if child.wait(timeout=5) == 77:
        raise SystemExit(77)
    raise RuntimeError("Publisher stopped during handshake")


def exchange(exe):
    with ExitStack() as peers:
        writer = start(peers, [exe, "--publish"])
        offer = line(writer, b"OFFER ")
        values = [int(v) for v in line(writer, b"HANDLES ").split()]
        with inherited(writer, values) as local:
            startup = STARTUPINFO(lpAttributeList={"handle_list": local})
            reader = start(peers, [exe, "--receive"], startupinfo=startup)
        reader.stdin.write(offer + b"\n" + b" ".join(str(v).encode() for v in local) + b"\n")
        reader.stdin.flush()
        written, _ = writer.communicate(b"inherited\n", timeout=25)
        print(written.decode(errors="replace").strip())
        if writer.returncode:
            raise RuntimeError("Publisher failed")
        # Reader cannot process the last ready point until the entire Vulkan
        # producer device, all its references and its process are gone.
        checked, _ = reader.communicate(b"exited\n", timeout=15)
        print(checked.decode(errors="replace").strip())
        if reader.returncode or b"after_exit=1" not in checked:
            raise RuntimeError("Consumer failed")


if __name__ == "__main__":
    exchange(sys.argv[1])
