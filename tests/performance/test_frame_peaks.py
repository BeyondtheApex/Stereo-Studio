"""Offline checks for raw frame peaks. No synthetic input enters the trend book."""
import csv
from pathlib import Path
import tempfile
import unittest

from frame_peaks import COUNTS, DURATIONS, SOLVER_COUNTS, SOLVER_TIMES, inspect, solver_fields, submissions


def sample(i):
    return {**dict.fromkeys(COUNTS, 0), **dict.fromkeys(DURATIONS, .02),
            "frame": i, "version": (1 << 40)+i, "frame_start_ns": 10000+i*20000000,
            "frame_ms": 4, "submit_ms": 1}


def log(row, point=1):
    start = row["frame_start_ns"]
    return ("gpu_submit source=render queue=0 slot=0 result=0 "
            f"version={row['version']} point={point} record_ns={start+100} "
            f"submit_ns={start+400100} locked_ns={start+500100} return_ns={start+900100}\n")


class Peaks(unittest.TestCase):
    def test_warmup_neighbors_and_deadlines(self):
        rows = [sample(i) for i in range(55)]
        rows[0]["frame_ms"] = 150
        rows[12]["frame_ms"] = 10
        rows[28]["frame_ms"] = 13
        rows[44]["submit_ms"] = 3
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder)/"frame.csv"
            with path.open("w", newline="", encoding="utf8") as stream:
                writer = csv.DictWriter(stream, fieldnames=rows[0])
                writer.writeheader()
                writer.writerows(rows)
            result = inspect(path, dict(warmup=1, budgetMs=10))
        self.assertEqual((result["frames"], result["missed"]), (54, 1))
        self.assertEqual((result["peak"]["frame"], result["submit"]["frame"]), (28, 44))
        self.assertEqual([r["frame"] for r in result["samples"]], [27, 28, 29, 43, 44, 45, 49, 50, 51])

    def test_step_diagnostics(self):
        rows = [{**sample(i), **dict.fromkeys(SOLVER_COUNTS, 0), **dict.fromkeys(SOLVER_TIMES, .1),
                 "px_solves": n, "sim_steps": n, "px_submits": 6*n, "px_solve_submits": 5*n,
                 "px_sdk_timed": 5*n, "px_publish_submits": n, "frame_ms": ms}
                for i, (n, ms) in enumerate(((0, 90), (1, 6), (2, 12), (2, 8), (1, 7)))]
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder)/"frame.csv"
            with path.open("w", newline="", encoding="utf8") as stream:
                writer = csv.DictWriter(stream, fieldnames=rows[0])
                writer.writeheader()
                writer.writerows(rows)
            settings = {"warmup": 1, "budgetMs": 10}
            groups = inspect(path, settings, solver=True)["bySteps"]
            self.assertEqual(set(groups), {"1", "2"})
            self.assertEqual(groups["1"]["over70pct"], 0)
            self.assertEqual(groups["2"]["over70pct"], 2)
            self.assertEqual(groups["2"]["missed"], 1)
            self.assertEqual(groups["2"]["peak"]["frame"], 2)
            self.assertEqual(groups["2"]["p95"]["px_sdk_timed"], 10)
            self.assertNotIn("px_sdk_wait_ms", inspect(path, settings)["peak"])
        for key, value in (("px_solves", 0), ("px_sdk_timed", 1), ("px_submits", 5),
                           ("px_wait_ms", -1), ("px_sdk_gpu_ms", "nan")):
            with self.assertRaises(ValueError):
                solver_fields({**rows[1], key: value})

    def test_handoff(self):
        row = sample(0)
        submissions(log(row), [row])
        self.assertEqual([row[k] for k in ("record_ms", "lock_ms", "dispatch_ms", "outside_ms")],
                         [.4, .1, .4, .1])
        for bad in ("", log(row)*2, log(sample(1)), log(row).replace("result=0", "result=-1"),
                    log(row).replace("locked_ns=510100", "locked_ns=11"),
                    log(row).replace("return_ns=910100", "return_ns=1510100")):
            with self.assertRaises(ValueError):
                submissions(bad, [row])
        with self.assertRaises(ValueError):
            submissions(log(row)+log(sample(1)), [row, sample(1)])


if __name__ == "__main__":
    unittest.main()
