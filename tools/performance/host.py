"""Counters for a single launched player, measured over its entire process lifetime.

Use HostCapture(proc).result() after proc.wait() or proc.communicate(). Keeping
the Popen object alive preserves the Windows handle even after the PID exits.
No sampler thread, injected code, global session or PID lookup in this path.
Optional HostDiagnostic samples only instrumented replays. Its counts are
lower bounds and must stay separate from the lifetime fields.
"""

from __future__ import annotations

import copy
import ctypes as ct
import math
import os
import struct
import subprocess
import sys
import threading
import time
from typing import Any


class _Memory(ct.Structure):
    """PROCESS_MEMORY_COUNTERS_EX, including every pointer-sized member."""

    _fields_ = (
        ("size", ct.c_uint32),
        ("faults", ct.c_uint32),
        ("peak_working_set", ct.c_size_t),
        ("working_set", ct.c_size_t),
        ("peak_paged_pool", ct.c_size_t),
        ("paged_pool", ct.c_size_t),
        ("peak_nonpaged_pool", ct.c_size_t),
        ("nonpaged_pool", ct.c_size_t),
        ("commit", ct.c_size_t),
        ("peak_commit", ct.c_size_t),
        ("private", ct.c_size_t),
    )


class _IoCounters(ct.Structure):
    _fields_ = tuple((name, ct.c_uint64) for name in (
        "reads", "writes", "others", "read_bytes", "write_bytes", "other_bytes"
    ))


def _capacity(wall_ms, cpu_ms, logical):
    # Windows accounts elapsed and scheduled time at different resolutions.
    # Retain the measured ratio even for very short-lived processes.
    if wall_ms is None or wall_ms <= 0 or cpu_ms is None:
        return None, None
    cores = cpu_ms / wall_ms
    return cores, (100 * cores / logical if logical else None)


def _unsupported(out, fields, reason):
    for key in fields:
        out[key] = None
        out["missing"][key] = reason


_TIME = ("wall_ms", "user_ms", "kernel_ms", "cpu_ms", "cpu_cores", "cpu_percent")
_MEMORY = ("peak_working_set_bytes", "peak_commit_bytes", "page_faults")
_IO = ("io_read_bytes", "io_write_bytes", "io_other_bytes")
_ALL = _TIME + _MEMORY + _IO + ("cycles",)


def _win32(out, handle):
    kernel = ct.WinDLL("kernel32", use_last_error=True)

    def query(fields, name, *values):
        function = getattr(kernel, name, None)
        if function is None:
            _unsupported(out, fields, name + " unavailable")
            return False
        function.restype = ct.c_int
        function.argtypes = [ct.c_void_p, *(type(value) for value in values)]
        if function(handle, *values):
            return True
        _unsupported(out, fields, f"{name} failed with Win32 code {ct.get_last_error()}")
        return False

    # FILETIME is a little-endian pair of 32-bit words in 100 ns units.
    start, stop, system, user = (ct.c_uint64() for _ in range(4))
    if query(_TIME, "GetProcessTimes", *map(ct.pointer, (start, stop, system, user))):
        if stop.value > start.value:
            out["wall_ms"] = (stop.value - start.value) / 10000
        else:
            _unsupported(out, ("wall_ms",), "Process clock did not advance")
        out["user_ms"] = user.value / 10000
        out["kernel_ms"] = system.value / 10000
        out["cpu_ms"] = (user.value + system.value) / 10000
        cores, percent = _capacity(out["wall_ms"], out["cpu_ms"], out["logical_processors"])
        out["cpu_cores"] = cores
        out["cpu_percent"] = percent
        if cores is None:
            _unsupported(out, ("cpu_cores", "cpu_percent"), "Elapsed time unavailable")
        elif percent is None:
            _unsupported(out, ("cpu_percent",), "Logical processor count unavailable")

    memory = _Memory(size=ct.sizeof(_Memory))
    if query(_MEMORY, "K32GetProcessMemoryInfo", ct.pointer(memory), ct.c_uint32(memory.size)):
        out["peak_working_set_bytes"] = memory.peak_working_set
        out["peak_commit_bytes"] = memory.peak_commit
        out["page_faults"] = memory.faults

    io = _IoCounters()
    if query(_IO, "GetProcessIoCounters", ct.pointer(io)):
        for key in _IO:
            out[key] = getattr(io, key[3:])

    cycles = ct.c_uint64()
    if query(("cycles",), "QueryProcessCycleTime", ct.pointer(cycles)):
        out["cycles"] = cycles.value


def _collect(process):
    windows = sys.platform == "win32"
    result = {
        "provider": "win32-process" if windows else "unavailable",
        "scope": "process-lifetime",
        "logical_processors": os.cpu_count(),
        "missing": {},
    }
    if not result["logical_processors"]:
        _unsupported(result, ("logical_processors",), "Logical processor count unavailable")
    _unsupported(result, ("context_switches", "hard_faults"),
                 "No per-process breakdown from the exit counters")
    _unsupported(result, ("cache_misses",), "No hardware performance counter trace")
    _unsupported(result, ("dram_read_bytes", "dram_write_bytes"),
                 "No memory-controller trace. Process I/O is not DRAM traffic")
    # Popen owns the handle. Never close it or reopen a PID that may be reused.
    handle = getattr(process, "_handle", None)
    if windows and handle:
        _win32(result, int(handle))
    else:
        _unsupported(result, _ALL, "A Windows Popen process handle is required")
    return result


class HostCapture:
    """Read the stopped process once and return independent JSON-safe copies."""

    def __init__(self, process: subprocess.Popen):
        self._process = process
        self._record: dict[str, Any] | None = None

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc, traceback):
        # Child lifetime, timeouts and error propagation belong to the runner.
        if exc_type is None and self._process.poll() is not None:
            self.result()

    def result(self) -> dict[str, Any]:
        if self._record is None:
            if self._process.poll() is None:
                raise RuntimeError("Wait for the child process before collecting host counters")
            self._record = _collect(self._process)
        return copy.deepcopy(self._record)


# Diagnostic mode only. SystemProcessInformation is version-sensitive. The
# offsets below are for the 64-bit Windows 10/11 layout (phnt/ntexapi.h).
# Both process and thread identity are checked before accepting any counters.
_PROCESS = struct.Struct(
    "<II8xII"       # next offset, threads, hard faults, peak threads
    "8xQ40xQ"       # creation time, process ID
    "40xI12xQ104x"  # total page faults, current working set
)
_THREAD = struct.Struct(
    "<16xQ16xQQ"    # creation time, owning process ID, thread ID
    "8xI12x"        # cumulative context switches
)


def _snapshot_row(data, used, pid, creation):
    """Return only our child. Never export the system buffer or process names."""
    if used <= 0 or used > len(data):
        raise ValueError("Invalid system snapshot length")
    offset = 0
    while offset + _PROCESS.size <= used:
        step, count, hard, high, born, owner, faults, rss = _PROCESS.unpack_from(data, offset)
        end = offset + step if step else used
        if end > used or step % 8 or end < offset + _PROCESS.size:
            raise ValueError("Incompatible process record size")
        if pid == owner:
            if born != creation:
                raise ValueError("Process identity changed")
            start = offset + _PROCESS.size
            if start + count * _THREAD.size > end or high < count or hard > faults:
                raise ValueError("Inconsistent task counters")
            threads = {}
            for n in range(count):
                joined, parent, tid, switches = _THREAD.unpack_from(data, start + n * _THREAD.size)
                if parent != pid or not tid or not joined or (tid, joined) in threads:
                    raise ValueError("Incompatible thread record")
                threads[tid, joined] = switches
            return hard, faults, rss, threads
        if not step:
            return None
        offset = end
    raise ValueError("Truncated process record")


class _WindowsSnapshot:
    def __init__(self, child):
        if (sys.platform != "win32" or ct.sizeof(ct.c_void_p) != 8
                or sys.getwindowsversion().major != 10):
            raise OSError("Snapshot layout only supported on 64-bit Windows 10/11")
        self.pid = child.pid
        clock = ct.WinDLL("kernel32", use_last_error=True).GetProcessTimes
        clock.argtypes = [ct.c_void_p] + [ct.POINTER(ct.c_uint64)] * 4
        clock.restype = ct.c_int
        start, end, kernel, user = (ct.c_uint64() for _ in range(4))
        if not clock(int(child._handle), *map(ct.byref, (start, end, kernel, user))):
            raise OSError(f"GetProcessTimes failed with Win32 code {ct.get_last_error()}")
        self.creation = start.value
        self.query = ct.WinDLL("ntdll").NtQuerySystemInformation
        self.query.argtypes = [ct.c_uint32, ct.c_void_p, ct.c_uint32, ct.POINTER(ct.c_uint32)]
        self.query.restype = ct.c_uint32
        self.buffer = ct.create_string_buffer(1024 * 1024)

    def read(self):
        used = ct.c_uint32()
        while True:
            status = self.query(5, self.buffer, len(self.buffer), ct.byref(used))
            if status == 0:
                return _snapshot_row(self.buffer, used.value, self.pid, self.creation)
            if status != 0xC0000004:  # STATUS_INFO_LENGTH_MISMATCH
                raise OSError(f"SystemProcessInformation failed with NTSTATUS 0x{status:08x}")
            # Protect this optional observer from an unbounded allocation.
            size = max(2 * len(self.buffer), used.value + 65536)
            if size > 64 * 1024 * 1024:
                raise OSError("System snapshot exceeds the 64 MiB observer budget")
            self.buffer = ct.create_string_buffer(size)


class _Observations:
    def __init__(self):
        self.switches = {}
        self.samples = self.peak_rss = self.peak_threads = 0
        self.hard = self.faults = 0

    def add(self, sample):
        hard, faults, rss, threads = sample
        if hard < self.hard or faults < self.faults:
            raise ValueError("Process fault counter decreased")
        for key, count in threads.items():
            if count < self.switches.get(key, 0):
                raise ValueError("Thread switch counter decreased")
        # Counts are cumulative since thread creation. Retain the last count
        # for each thread even if the next poll sees only its replacement.
        self.switches.update(threads)
        self.hard, self.faults = hard, faults
        self.peak_rss = max(self.peak_rss, rss)
        self.peak_threads = max(self.peak_threads, len(threads))
        self.samples += 1


class HostDiagnostic:
    """Explicit out-of-band sampling for a separate, instrumented replay.

    This is deliberately separate from HostCapture. Short-lived threads can
    fall between polls. Switch and fault counts are lower bounds. Call result()
    after leaving the context. The caller retains ownership of the process.
    """

    def __init__(self, process: subprocess.Popen, *, interval_ms: float = 250):
        if not math.isfinite(interval_ms) or interval_ms <= 0:
            raise ValueError("A positive finite sampling interval is required")
        self._process = process
        self._period = interval_ms
        self._stop = threading.Event()
        self._worker = threading.Thread(target=self._collect, name="HostDiagnostic")
        self._record = None

    def _collect(self):
        thread_clock = getattr(time, "thread_time_ns", None)
        started = thread_clock() if thread_clock else None
        counts = _Observations()
        total = longest = calls = 0
        first = last = None
        failure = None
        try:
            reader = _WindowsSnapshot(self._process)
            while not self._stop.is_set():
                start = time.monotonic_ns()
                row = reader.read()
                end = time.monotonic_ns()
                calls += 1
                total += end - start
                longest = max(longest, end - start)
                if row is None:
                    break
                counts.add(row)
                last = (end - self._start) / 1e6
                if first is None:
                    first = last
                if self._stop.wait(self._period / 1000):
                    break
        except (OSError, AttributeError, TypeError, OverflowError, MemoryError, ValueError, struct.error) as error:
            failure = str(error) or type(error).__name__
        if not counts.samples and not failure:
            failure = "No live process sample"
        self._record = {
            "provider": "win32-system-process-snapshot",
            "scope": "sampled-lower-bound",
            "interval_ms": self._period,
            "queries": calls,
            "observer_cpu_ms": ((thread_clock() - started) / 1e6 if thread_clock else None),
            "query_ms": total / 1e6,
            "max_query_ms": longest / 1e6,
            "samples": counts.samples,
            "first_observation_ms": first,
            "last_observation_ms": last,
            "observed_context_switches": None if failure else sum(counts.switches.values()),
            "observed_hard_faults": None if failure else counts.hard,
            "observed_page_faults": None if failure else counts.faults,
            "observed_threads": None if failure else len(counts.switches),
            "observed_active_threads_peak": None if failure else counts.peak_threads,
            "observed_working_set_peak_bytes": None if failure else counts.peak_rss,
            "unavailable": failure,
        }

    def __enter__(self):
        self._start = time.monotonic_ns()
        self._worker.start()
        return self

    def __exit__(self, exc_type, exc, traceback):
        self._stop.set()
        self._worker.join()

    def result(self) -> dict[str, Any]:
        if self._record is None or self._worker.is_alive():
            raise RuntimeError("Finish the diagnostic context before collecting the observations")
        return self._record.copy()
