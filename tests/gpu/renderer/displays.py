"""Exercise hidden WSI windows and the private desktop XR fixture together."""
import json
import shutil
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

node, exe, folder, manifest, single, prism, relay = sys.argv[1:]
src = Path(__file__).resolve().parent
out = Path(folder).resolve()
out.mkdir(parents=True, exist_ok=True)
sys.path.insert(0, str(src.parents[1]/'xr'))
from mock_run import test_environment
from check_window import check_arrays

sys.path.insert(0, str(src/"pass"))
from fixtures import package as declare

for name, binary in (("pigment", single), ("prism", prism), ("relay", relay)):
    declare(out, name, Path(binary))
    shutil.copyfile(binary, out / "filters" / name / (name + ".dll"))

for case in ("Displays", "DisplaysSrgb", "DisplaysPigment", "DisplaysPrism", "DisplaysRelay"):
    linear = case == "DisplaysSrgb"
    package = out / (case + ".ir.json")
    build = src.parents[2] / "authoring/build.mjs"
    subprocess.run([node, build, "--renderer", src/(case+".ts"), "--shaders", src/"displays.json",
                    "--out", package], cwd=out, check=True, timeout=70)
    with TemporaryDirectory(dir=out) as tmp:
        folder = Path(tmp)
        env = test_environment(Path(manifest), folder, no_haptics=True)
        pixels = folder / "released.rgba"
        env['STUDIO_TEST_XR_RELEASED'] = str(pixels)
        if not linear:
            env['STUDIO_TEST_XR_UNORM'] = '1'
        if case == "DisplaysRelay":
            env["VK_INSTANCE_LAYERS"] = "VK_LAYER_KHRONOS_validation"
        proc = subprocess.run([exe, package], cwd=folder, env=env, timeout=50,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        log = proc.stdout.decode("utf8", errors="replace")
        print(log, flush=True)
        if proc.returncode or "Validation Error" in log:
            raise AssertionError("Display or external queue failed " + case)
        filters = [line for line in log.splitlines() if line.startswith("filter views=")]
        expected = []
        if case in ("DisplaysPigment", "DisplaysPrism", "DisplaysRelay"):
            work = "calls=24 waits=0" if case == "DisplaysPigment" else "calls=16 waits=16"
            expected.append("filter views=3 samples=8 resets=4 " + work)
        if filters != expected:
            raise AssertionError((case, "Unexpected filter work", filters))
        events = [json.loads(line) for line in (folder/'device.jsonl').read_text().splitlines()]
        frames = [e for e in events if e['type'] == 'frame']
        times = [f['predictedDisplayNs'] for f in frames]
        assert [f['frame'] for f in frames] == list(range(1,10)) and times == sorted(set(times))
        error = check_arrays((folder/'expected.rgba').read_bytes(), pixels.read_bytes(), 1 if linear else 0)
        (out/(case+'.json')).write_text(json.dumps(dict(error=error,times=times,eyes=16)), encoding="utf8")
        print(case, "released eyes=16 maximum error", error)
