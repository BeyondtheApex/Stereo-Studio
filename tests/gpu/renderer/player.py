"""Exercise the actual studio entry without loading a world on the render path."""
from pathlib import Path
import csv
import json
import os
import struct
import subprocess
import sys

src = Path(__file__).resolve().parent
root = src.parents[2]
node, exe, output = sys.argv[1:]
folder = Path(output).resolve()
folder.mkdir(parents=True, exist_ok=True)
os.environ["VK_ADD_LAYER_PATH"] = str(Path(os.environ["VULKAN_SDK"]) / "Bin")


def build(name):
    p = folder / (name + ".ir.json")
    subprocess.run([node, root / "authoring/build.mjs", "--renderer", src / (name + ".ts"),
                    "--shaders", src / "shaders.json", "--out", p], cwd=folder, check=True, timeout=75)
    return p


def run(file, *args, fail=False):
    p = subprocess.run([exe, "--headless", "--program", file, *args], cwd=folder,
                       capture_output=True, text=True, errors="replace", timeout=40)
    log = p.stdout + p.stderr
    if bool(p.returncode) != fail or ("device=" in log) == fail:
        raise AssertionError((file, p.returncode, log))
    if not fail and ("Vulkan errors=0 warnings=0" not in log or "physics steps=" in log):
        raise AssertionError(log)
    print(log.strip())
    return log


probe = folder / "compute-only.json"
probe.write_text(json.dumps({
    "format": "studio-compute", "version": 1,
    "compute": {"version": 1,
                "buffers": [dict(name="value", kind="structured", life="persistent", stride=4, length=1, capacity=1,
                                 fields=[dict(name="value", scalar="uint", lanes=1, offset=0)])],
                "steps": [dict(op="fill", name="write", value=3, target=dict(resource="value", offset=0, bytes=4))]}
}), encoding="utf8")
assert "Compute programs cannot use scene option --watch" in run(probe, "--watch", fail=True)

for case in ["Triangle", "Compute", "Playback"]:
    file = build(case)
    out = folder / case
    metrics = folder / (case + ".csv")
    log = run(file, "--frames", "13", "--warmup", "2", "--metrics", metrics, "--profile", "--validate", "--readback", out)
    rows = list(csv.DictReader(metrics.open(encoding='utf8')))
    assert [int(r["frame"]) for r in rows] == list(range(2, 13))
    assert all(float(r["gpu_ms"]) > 0 for r in rows)
    assert "submissions=" + ("29" if case == "Playback" else "13") in log
    if case == "Triangle":
        result = (out / "image.bin").read_bytes()
        expected = b"".join(bytes((255 * (8 <= y < 56 and 4 * abs(2*x - 95) < 3 * (111 - 2*y)), 0, 0, 255))
                            for y in range(64) for x in range(96))
        assert result == expected
        assert all(int(r["draws"]) == 1 and int(r["readback_bytes"]) == len(result) for r in rows)
    else:
        buf = out / ("numbers.bin" if case == "Compute" else "statistics.numbers.bin")
        assert struct.unpack("<19I", buf.read_bytes()) == tuple(3 * i + 7 for i in range(19))
        if case == "Compute":
            assert all(int(r["dispatches"]) == 1 and int(r["readback_bytes"]) == 76 for r in rows)
        if case == "Playback":
            assert (out / "filter.result.bin").read_bytes() == bytes([0, 255, 255, 255]) * 35
            assert [int(r["submissions"]) for r in rows] == [2 + int(i % 6 == 0) for i in range(2, 13)]
doc = json.loads(file.read_text(encoding="utf8"))
doc["pipelines"][0]["links"][0]["producer"] = "unknown"
bad = folder / "broken.ir.json"
bad.write_text(json.dumps(doc), encoding="utf8")
assert "unknown" in run(bad, fail=True)
assert "Unbound Renderer" in run(build("Consume"), fail=True)
doc = json.loads((folder / "Triangle.ir.json").read_text(encoding="utf8"))
doc["outputs"][0]["name"] = "aux.z"
bad.write_text(json.dumps(doc), encoding="utf8")
assert "Reserved" in run(bad, "--readback", folder / "reserved", fail=True)
assert "aliases" in run(folder / "Triangle.ir.json", "--metrics", folder / "Triangle/image.bin",
                        "--readback", folder / "Triangle", fail=True)
doc["outputs"][0]["name"] = "safe"
doc["steps"][0]["vertex"]["module"] = "0" * 64
bad.write_text(json.dumps(doc), encoding="utf8")
run(bad, fail=True)

# The player must make its format decision and compile exactly the same
# decoded document. Reject duplicate decoded names at nested and root levels.
source = (folder / "Triangle.ir.json").read_text(encoding="utf8")
for name, escaped in [('format', r'fo\u0072mat'), ('vertices', r'vertic\u0065s')]:
    raw = source.replace('"'+name+'":', '"'+escaped+'":1,"'+name+'":', 1)
    assert raw != source
    bad.write_text(raw, encoding="utf8")
    assert 'Duplicate program property' in run(bad, fail=True)
bad.write_text('['*40 + '0' + ']'*40, encoding='utf8')
assert 'nested too deeply' in run(bad, fail=True)
bad.write_bytes(source.encode("utf8")+b'\0{}')
assert 'zero byte' in run(bad, fail=True)
