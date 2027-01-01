"""Native input binding through the actual file player's admission and presentation."""
import csv
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

node, exe, folder, manifest = sys.argv[1:]
tests = Path(__file__).resolve().parents[1]
src = tests / "gpu" / "renderer"
out = Path(folder).resolve()
out.mkdir(parents=True, exist_ok=True)
sys.path.insert(0, str(tests / "xr"))
from mock_run import test_environment

plan = out / "displays.ir.json"
subprocess.run([node, tests.parent / "authoring/build.mjs", "--renderer", src / "Displays.ts",
                "--shaders", src / "displays.json", "--out", plan], cwd=out, check=True, timeout=70)
for mode, error in (("missing", "Missing Renderer input camera/observations"),
                    ("typo", "duplicate Renderer input camera/observation"),
                    ("duplicate", "duplicate Renderer input camera/observations"),
                    ("extra", "duplicate Renderer scene camera/unknown"),
                    ("none", "binding returned no sources")):
    p = subprocess.run([exe, mode, "--program", plan, "--headless", "--frames", "1"], cwd=out, timeout=12,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    assert p.returncode and error in p.stdout and "device=" not in p.stdout and "activated" not in p.stdout, p.stdout

for xr in (False, True):
    n = 3 if xr else 13
    dst = out / ("headset" if xr else "native")
    dst.mkdir(exist_ok=True)
    with TemporaryDirectory(dir=dst) as tmp:
        env = test_environment(Path(manifest), Path(tmp), no_haptics=True) if xr else os.environ.copy()
        env["VK_ADD_LAYER_PATH"] = str(Path(env["VULKAN_SDK"]) / "Bin")
        if xr:
            env["STUDIO_TEST_XR_UNORM"] = "1"
            env["STUDIO_TEST_XR_RELEASED"] = str(Path(tmp) / "released.rgba")
        args = [exe, "publish", "--program", plan, "--frames", str(n), "--fps", "90", "--time", ".25",
                "--metrics", dst / "frames.csv", "--profile", "--validate", "--readback", dst, "--headless"]
        if xr:
            args.append("--xr")
        p = subprocess.run(args, cwd=tmp, env=env, timeout=50, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True, errors="replace")
        print(p.stdout)
        assert not p.returncode and "Vulkan errors=0 warnings=0" in p.stdout
        assert f"renderer frames={n} programs=4 submissions={n*4}" in p.stdout
        assert p.stdout.count("activated observation feed") == 1 and "physics steps=" not in p.stdout
        rows = list(csv.DictReader((dst / "frames.csv").read_text().splitlines()))
        assert len(rows) == n and all(float(r["gpu_ms"]) > 0 and int(r["draws"]) == 4 for r in rows)
        reference = (dst / "camera.reference.bin").read_bytes()
        pixels = 160*96
        left, right, marker = [reference[i*pixels*4:(i+1)*pixels*4] for i in range(3)]
        assert marker == bytes([255, 0, 255, 255])*pixels and left != right
        if xr:
            released = (Path(tmp) / "released.rgba").read_bytes()
            assert len(released) == 2*n*pixels*4 and released.endswith(right+left)
        else:
            assert left == bytes([0, 0, 0, 255])*pixels and right == bytes([255, 255, 0, 255])*pixels
