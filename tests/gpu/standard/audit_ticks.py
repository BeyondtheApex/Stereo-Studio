"""Inventory raw Executor timing series. Keep the source and all outliers intact."""
import argparse
import csv
import json
import math
import os
from pathlib import Path


def stream(path):
    if path.name == "timing.log":
        with path.open(encoding="utf8", errors="replace") as src:
            for line in src:
                words = line.split()
                if len(words) == 8 and words[0] == "pair":
                    for col in (4, 7):
                        yield "standard", words[1], "reference" if col == 4 else "variant", float(words[col])
        return
    if path.suffix != ".csv":
        return
    with path.open(encoding="utf-8-sig", errors="replace", newline="") as src:
        rows = csv.reader(src)
        fields = next(rows, [])
        if fields[:4] == ["frame", "record_submit_ms", "wait_ms", "gpu_ms"]:
            label, columns = "host", ["gpu_ms"]
        elif fields[:2] == ["index", "steps"] and "frontGpuMs" in fields:
            label, columns = "session", ["graphicsMs", "frontGpuMs", "monitorMs", "meterMs", "finderMs", "cameraMs"]
        elif fields[:3] == ["index", "frame_ms", "record_ms"] and "gpu_ms" in fields:
            label, columns = "pool", ["gpu_ms"]
        elif fields[:4] == ["index", "frame_ms", "wait_ms", "logic_ms"] and "gpu_ms" in fields:
            label, columns = "flow", ["gpu_ms"]
        else:
            return
        indexes = [(fields.index(k), k) for k in columns if k in fields]
        for row in rows:
            for i, col in indexes:
                if len(row) > i and row[i] and float(row[i]) != 0:
                    yield label, row[0], col, float(row[i])


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--root", type=Path, nargs="+", required=True)
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--limit-ms", type=float, default=120000)
    args = p.parse_args()
    report = dict(limitMs=args.limit_ms, sources={}, outliers=[])
    for root in args.root:
        for folder, dirs, names in os.walk(root.resolve()):
            dirs[:] = [s for s in dirs if not s.endswith("-src") and s not in
                       ("build", "node_modules", ".git", ".studio", "CMakeFiles", "deps")]
            for name in names:
                if name != "timing.log" and not name.endswith(".csv"):
                    continue
                path = Path(folder) / name
                for label, index, field, value in stream(path):
                    data = report["sources"].setdefault(str(path), dict(group=label, fields={}, samples=0, outliers=0))
                    item = data["fields"].setdefault(field, dict(samples=0, outliers=0))
                    item["samples"] += 1
                    data["samples"] += 1
                    if not math.isfinite(value) or value < 0 or value > args.limit_ms:
                        item["outliers"] += 1
                        data["outliers"] += 1
                        report["outliers"].append(dict(path=str(path), index=index, field=field, gpuMs=str(value)))
    groups = report["totals"] = {}
    for f in report["sources"].values():
        total = groups.setdefault(f["group"], dict(files=0, samples=0, outliers=0))
        total["files"] += 1
        for k in ("samples", "outliers"):
            total[k] += f[k]
    args.out.write_text(json.dumps(report, allow_nan=False, indent=2) + "\n", encoding="utf8")
    print(groups)


if __name__ == "__main__":
    main()
