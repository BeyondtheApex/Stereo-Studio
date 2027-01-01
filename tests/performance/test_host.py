"""Independent process controls for the engine's out-of-band host counters."""
import ctypes as ct
import json
from pathlib import Path
import struct
import subprocess
import sys
import threading
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.performance import host as host_api
from tools.performance.host import HostCapture, HostDiagnostic, _capacity, _snapshot_row, _Observations


class HostTest(unittest.TestCase):
    def test_normalization(self):
        self.assertEqual(_capacity(25, 50, 8), (2, 25))
        self.assertEqual(_capacity(25, 0, 8), (0, 0))
        self.assertEqual(_capacity(25, 50, None), (2, None))
        self.assertEqual(_capacity(0, 1, 1), (None, None))
        self.assertEqual(_capacity(None, 1, 1), (None, None))

    def test_live_child_is_owned_by_caller(self):
        command = [sys.executable, "-c", "import sys; sys.stdin.buffer.read()"]
        with subprocess.Popen(command, stdin=subprocess.PIPE) as process:
            with mock.patch.object(threading.Thread, "start", side_effect=AssertionError):
                with HostCapture(process) as host:
                    with self.assertRaises(RuntimeError):
                        host.result()
                self.assertIsNone(process.poll())
            process.communicate(b"finish", timeout=20)
            first = host.result()
            self.assertEqual(process.wait(), 0)
            first["missing"].clear()
            second = host.result()
            self.assertIn("cache_misses", second["missing"])
            self.assertIsNone(second["dram_read_bytes"])
            self.assertIsNone(second["hard_faults"])
            self.assertIsNone(second["context_switches"])
            json.dumps(second, allow_nan=False)

    @unittest.skipUnless(sys.platform == "win32", "Windows lifetime API")
    def test_after_exit_with_nonzero_status(self):
        size = 48 * 1024 * 1024
        source = (
            "import sys, time\n"
            f"x=bytearray({size})\n"
            "for i in range(0,len(x),4096): x[i]=1\n"
            "until=time.process_time()+.08\n"
            "while time.process_time()<until: sum(range(8192))\n"
            "sys.stdout.buffer.write(b'x'*32768)\n"
            "sys.exit(9)\n"
        )
        with subprocess.Popen([sys.executable, "-c", source], stdout=subprocess.PIPE) as child:
            out, _ = child.communicate(timeout=30)
            self.assertEqual(len(out), 32768)
            self.assertEqual(child.returncode, 9)
            # Deliberately attach only after exit, using the retained handle.
            counters = HostCapture(child).result()
            self.assertEqual(child.wait(), 9)
        self.assertGreater(counters["wall_ms"], 0)
        self.assertGreater(counters["cpu_ms"], 0)
        self.assertAlmostEqual(counters["user_ms"] + counters["kernel_ms"], counters["cpu_ms"])
        self.assertAlmostEqual(counters["cpu_ms"] / counters["wall_ms"], counters["cpu_cores"])
        self.assertGreater(counters["cycles"], 0)
        self.assertGreaterEqual(counters["peak_working_set_bytes"], size)
        self.assertGreaterEqual(counters["peak_commit_bytes"], size)
        self.assertGreater(counters["page_faults"], 0)
        self.assertGreaterEqual(counters["io_write_bytes"], len(out))
        self.assertTrue(all(counters[k] is None for k in counters["missing"]))

    def test_failure_record_is_complete(self):
        child = mock.Mock(spec=["poll"])
        child.poll.return_value = 0
        result = HostCapture(child).result()
        self.assertIsNone(result["peak_working_set_bytes"])
        self.assertIn("io_write_bytes", result["missing"])
        self.assertIn("cpu_cores", result["missing"])



class SnapshotTest(unittest.TestCase):
    def test_record_boundaries_and_identity(self):
        # Write public/native offsets independently of the decoder format.
        data = bytearray(2 * 256 + 80)
        struct.pack_into("<I", data, 0, 256)
        struct.pack_into("<I", data, 256 + 4, 1)
        struct.pack_into("<II", data, 256 + 16, 3, 4)
        struct.pack_into("<Q", data, 256 + 32, 12345678)
        struct.pack_into("<Q", data, 256 + 80, 123)
        struct.pack_into("<I", data, 256 + 128, 75)
        struct.pack_into("<Q", data, 256 + 144, 1048576)
        struct.pack_into("<Q", data, 512 + 16, 12350000)
        struct.pack_into("<QQ", data, 512 + 40, 123, 234)
        struct.pack_into("<I", data, 512 + 64, 34)
        self.assertEqual(_snapshot_row(data, len(data), 123, 12345678),
                         (3, 75, 1048576, {(234, 12350000): 34}))
        self.assertIsNone(_snapshot_row(data, len(data), 995, 12345678))
        for size in (0, 255, 256, len(data) - 1, len(data) + 1):
            with self.assertRaises(ValueError):
                _snapshot_row(data, size, 123, 12345678)
        with self.assertRaises(ValueError):
            _snapshot_row(data, len(data), 123, 12345679)
        struct.pack_into("<Q", data, 512 + 40, 124)
        with self.assertRaises(ValueError):
            _snapshot_row(data, len(data), 123, 12345678)

    def test_query_growth_exhaustion_and_os_failure(self):
        # Exercise the native retry protocol without relying on the host's
        # number of processes. The empty record is for a different PID.
        reader = host_api._WindowsSnapshot.__new__(host_api._WindowsSnapshot)
        reader.pid, reader.creation = 3, 17
        reader.buffer = ct.create_string_buffer(128)
        lengths = []

        def query(kind, buffer, capacity, used):
            self.assertEqual(kind, 5)
            lengths.append(capacity)
            ct.cast(used, ct.POINTER(ct.c_uint32)).contents.value = 256
            return 0 if capacity >= 256 else 0xC0000004

        reader.query = query
        self.assertIsNone(reader.read())
        self.assertEqual(len(lengths), 2)
        self.assertGreaterEqual(lengths[1], 256)

        def too_large(kind, buffer, capacity, used):
            ct.cast(used, ct.POINTER(ct.c_uint32)).contents.value = 64 * 1024 * 1024 + 1
            return 0xC0000004

        reader.query = too_large
        with self.assertRaisesRegex(OSError, "observer budget"):
            reader.read()
        reader.query = mock.Mock(return_value=0xC0000022)
        with self.assertRaisesRegex(OSError, "0xc0000022"):
            reader.read()
        reader.query.assert_called_once()

    def test_counter_history(self):
        stats = _Observations()
        stats.add((1, 2, 100, {(11, 1000): 4, (12, 1001): 9}))
        stats.add((1, 4, 80, {(11, 1000): 12}))
        stats.add((2, 8, 90, {(11, 1002): 2}))
        self.assertEqual(sum(stats.switches.values()), 23)
        self.assertEqual(stats.peak_threads, 2)
        self.assertEqual(stats.peak_rss, 100)
        with self.assertRaises(ValueError):
            stats.add((2, 8, 100, {(11, 1002): 1}))
        with self.assertRaises(ValueError):
            stats.add((1, 8, 100, {}))

    def test_observer_failure_is_explicit(self):
        with mock.patch.object(host_api, "_WindowsSnapshot", side_effect=OSError("Unsupported layout")):
            with HostDiagnostic(mock.Mock()) as diagnostic:
                pass
        record = diagnostic.result()
        self.assertIn("Unsupported layout", record["unavailable"])
        self.assertIsNone(record["observed_context_switches"])
        self.assertIsNone(record["observed_hard_faults"])
        for invalid in (0, -1, float("nan"), float("inf")):
            with self.assertRaises(ValueError):
                HostDiagnostic(mock.Mock(), interval_ms=invalid)

    def test_missing_live_sample_and_caller_ownership(self):
        seen = threading.Event()

        def no_match():
            seen.set()
            return None

        child = mock.Mock()
        with mock.patch.object(host_api, "_WindowsSnapshot") as source:
            source.return_value.read.side_effect = no_match
            diagnostic = HostDiagnostic(child)
            with self.assertRaises(RuntimeError):
                diagnostic.result()
            with diagnostic:
                self.assertTrue(seen.wait(timeout=5))
        child.kill.assert_not_called()
        child.wait.assert_not_called()
        self.assertEqual(diagnostic.result()["samples"], 0)
        self.assertIn("No live process sample", diagnostic.result()["unavailable"])
        self.assertIsNone(diagnostic.result()["observed_page_faults"])

    @unittest.skipUnless(sys.platform == "win32" and sys.maxsize > 2**32, "64-bit Windows snapshot")
    def test_live_waiting_process(self):
        command = [sys.executable, "-c",
                   "import time\n"
                   "for _ in range(90): time.sleep(.005)\n"]
        with subprocess.Popen(command) as child:
            with HostDiagnostic(child, interval_ms=30) as diagnostic:
                self.assertEqual(child.wait(timeout=20), 0)
            final = HostCapture(child).result()
        report = diagnostic.result()
        self.assertIsNone(report["unavailable"], report)
        self.assertGreaterEqual(report["samples"], 2)
        self.assertGreaterEqual(report["observer_cpu_ms"], 0)
        self.assertGreater(report["query_ms"], 0)
        self.assertLessEqual(report["max_query_ms"], report["query_ms"])
        self.assertGreater(report["observed_context_switches"], 10)
        self.assertGreaterEqual(report["observed_hard_faults"], 0)
        self.assertLessEqual(report["observed_hard_faults"], report["observed_page_faults"])
        self.assertLessEqual(report["observed_page_faults"], final["page_faults"])
        self.assertLessEqual(report["observed_working_set_peak_bytes"], final["peak_working_set_bytes"])
        json.dumps(report, allow_nan=False)


if __name__ == "__main__":
    unittest.main()
