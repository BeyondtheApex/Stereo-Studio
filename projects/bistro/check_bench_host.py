"""Offline checks for the native host comparison, independent of any GPU or scene."""
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import numpy as np

from bake import digest
from bench_host import METRICS, compare, describe, measure, order_for, samples, sensors, telemetry


class Comparison(unittest.TestCase):
    def test_pairs(self):
        self.assertEqual(order_for(3), "ABBABAABABBA")
        with self.assertRaises(ValueError):
            order_for(0)
        values = [10, 9, 7, 9, 11, 14, 12, 8]
        runs = [dict(host=host, **{k: describe(np.array([v])) for k in METRICS})
                for host, v in zip(order_for(2), values, strict=True)]
        result = compare(runs)["submitMs"]["p50"]
        self.assertEqual(result, dict(A=11, B=8.5, pairedBminusA=-2.5, pairedAbs=2.5, AB=-2.5, BA=-2.5))
        # The directions must remain distinct even when the pooled median is zero.
        for run, value in zip(runs, [3, 2, 4, 3, 4, 3, 3, 2], strict=True):
            run["gpuMs"] = describe(np.array([value]))
        result = compare(runs)["gpuMs"]["mean"]
        self.assertEqual((result["AB"], result["BA"], result["pairedAbs"]), (-1, 1, 1))
        with self.assertRaises(ValueError):
            compare(runs[:-1])
        with self.assertRaises(ValueError):
            compare(runs[1:] + runs[:1])

    def test_tails(self):
        data = describe(np.arange(1., 101.))
        self.assertEqual([data[k] for k in ("p50", "p95", "p99", "worstRouteFrame")], [50, 95, 99, 99])
        self.assertEqual(data["over"]["60Hz"], 84)
        for invalid in ([], [np.nan], [np.inf], [-1.]):
            with self.assertRaises(ValueError):
                describe(np.array(invalid))

    def test_sensor_windows(self):
        with TemporaryDirectory() as directory:
            file = Path(directory) / "gpu.csv"
            file.write_text("2026/12/31 10:00:00.000, 100, 200, 90, N/A, 73, 500, Active, 50, 60, 70, 80\n"
                            "2026/12/31 10:00:00.200, 104, 200, 94, N/A, 75, 500, Active, 100050, N/A, 1, 80\n"
                            "2026/12/31 10:00:00.400, 500, 100, 0, 40, 70, 500, Active, 100060, 0, 2, 90\n"
                            "incomplete, tail")
            trace = list(samples(file))
            self.assertEqual(len(trace), 3)
            clock = dict(utcStartNs=trace[0][0], utcEndNs=trace[1][0])
            result = sensors(trace, clock)
            self.assertEqual(result["samples"], 2)
            self.assertEqual(result["clocks.current.graphics"], 102)
            self.assertAlmostEqual(result["sw_power_cap"], .5, places=5)
            self.assertEqual(result["hw_power_brake_slowdown"], 0)
            for missing in ("power.draw", "sw_thermal_slowdown", "hw_thermal_slowdown"):
                self.assertIsNone(result[missing])
            for invalid in (trace[:1], trace[::-1], trace[:1] + trace):
                with self.assertRaises(ValueError):
                    sensors(invalid, clock)
            with patch("bench_host.subprocess.Popen") as launch:
                launch.return_value.poll.return_value = 1
                with self.assertRaisesRegex(RuntimeError, "stopped early"):
                    with telemetry("smi", file.with_suffix(".log"), "0"):
                        pass
                launch.return_value.wait.assert_called_once()

    def test_trace(self):
        with TemporaryDirectory() as directory:
            path = Path(directory)
            def save(name, value):
                (path / (name + ".json")).write_text(json.dumps(value))
            draw = dict(op="graphics", indices={}, indirect={})
            save("scene", dict(steps=[draw]*3+[dict(op="compute")]))
            (path / "parameters.bin").write_bytes(b"route")
            cfg = dict(capture=[], validate=False, fsr=False, steps=False, firstFrame=False, memory=False,
                       debug=False, frames=3, warmup=1, playerSha256="a", plan=str(path / "scene.json"),
                       planSha256=digest(path / "scene.json"), parametersSha256=digest(path / "parameters.bin"))
            gpu = dict(submissions=3, draws=9, dispatches=3, guardDispatches=18, hierarchyReads=0, hostCopies=0)
            report = dict(config=cfg, gpu=gpu, errors=0, warnings=0, external=dict(calls=0), adapter="test",
                          driverVersion=1, apiVersion=1, timestampNs=1, uploadBytes=16, textureBytes=0,
                          planMs=1, deviceMs=1, pipelineMs=1, uploadMs=1, buildMs=1, hierarchyBytes=0, scratchBytes=0)
            save("run", report)
            save("input", cfg)
            save("process", dict(startNs=10, endNs=20, utcStartNs=100, utcEndNs=110))
            csv = path / "frames.csv"
            csv.write_text("frame,submitMs,waitMs,gpuMs,intervalMs\n0,99,99,99,99\n1,1,1,1,1\n2,2,2,2,2\n")
            _, run = measure(path, "a")
            self.assertEqual((run["frames"], run["gpuMs"]["worst"], run["gpuMs"]["worstRouteFrame"]), (2, 2, 1))
            with self.assertRaises(ValueError):
                measure(path, "b")
            for item, key, value in ((gpu, "dispatches", 2), (gpu, "hostCopies", 4),
                                     (report, "warnings", 1), (cfg, "memory", True)):
                old = item[key]
                item[key] = value
                save("run", report)
                save("input", cfg)
                with self.assertRaises(ValueError):
                    measure(path, "a")
                item[key] = old
            cfg["lightingControl"] = {"mode": "precise"}
            save("run", report)
            save("input", cfg)
            with self.assertRaisesRegex(ValueError, "Diagnostic run"):
                measure(path, "a")
            del cfg["lightingControl"]
            save("run", report)
            save("input", cfg)
            csv.write_text(csv.read_text().replace("2,2,2,2,2", "1,2,2,2,2"))
            with self.assertRaisesRegex(ValueError, "Incomplete trace"):
                measure(path, "a")
            (path / "parameters.bin").write_bytes(b"other route")
            with self.assertRaisesRegex(ValueError, "Mismatched input"):
                measure(path, "a")


if __name__ == "__main__":
    unittest.main()
