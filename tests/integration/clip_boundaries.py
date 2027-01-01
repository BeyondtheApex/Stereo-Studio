"""Compare actual poses and both eyes on either side of an authored cut."""
import argparse
import csv
import json
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def run(*command):
    result = subprocess.run(command, cwd=ROOT, capture_output=True, timeout=90,
                            encoding="utf8", errors="replace")
    if result.returncode:
        raise RuntimeError(result.stdout + result.stderr)
    return result.stdout + result.stderr


def check(studio, node, out):
    source = Path(os.environ.get("STUDIO_TEST_PERFORMANCE", ROOT / "authoring/performance.ir.json"))
    ir = json.loads(source.read_bytes())
    # Freeze clip phase, keeping the original rig, camera, lighting and world.
    older = dict(clip="walk", start=0, end=1, offset=0.5, speed=0)
    newer = dict(clip=0, start=1, end=4, offset=0.5, speed=0)
    cut = [dict(older, includeEnd=False), newer]

    def sample(label, time, clips, validate=False):
        ir["skeleton"]["clips"] = clips
        path = out / (label + ".ir.json")
        path.write_text(json.dumps(ir), encoding="utf8")
        if validate:
            run(node, "authoring/build.mjs", "--verify", path)
        actors, images = out / (label + ".csv"), out / label
        log = run(studio, "--program", path, "--headless", "--validate", "--time", str(time),
                  "--frames", "1", "--fps", "90", "--rate", "120", "--workers", "0",
                  "--size", "512x288", "--sequence", images, "--actors", actors, "--no-capture")
        assert "Vulkan errors=0 warnings=0" in log, log
        with actors.open(encoding="utf8", newline="") as stream:
            [pose] = csv.DictReader(stream)
        assert abs(float(pose["local_s"]) - time) < 1e-6
        eyes = [image.read_bytes() for image in sorted(images.glob("*.png"))]
        assert len(eyes) == 2 and eyes[0] != eyes[1]
        return pose, eyes

    left = sample("outgoing", 0.95, [older])
    assert sample("before", 0.95, cut) == left
    right = sample("incoming", 1, [newer])
    assert sample("at", 1, cut, True) == right
    assert sample("after", 1.05, cut) == sample("later", 1.05, [newer])
    legacy = sample("legacy", 1, [older, newer])
    assert sample("closed", 1, [dict(older, includeEnd=True), newer]) == legacy
    assert sample("overlap", 1, [dict(older, end=1.25), newer]) == legacy
    assert legacy[0] != right[0] and all(a != b for a, b in zip(legacy[1], right[1]))
    print("Verified hard and blended cuts on both eyes at exact, earlier and later times")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--studio", required=True, type=Path)
    parser.add_argument("--node", default="node")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="studio-clip-") as temp:
        check(args.studio.resolve(), args.node, Path(temp))
