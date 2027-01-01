"""A retired capture changing formats cannot inherit the previous depth plane."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile


def check(native, cases):
    with tempfile.TemporaryDirectory(prefix="exposure-reload-") as tmp:
        subprocess.run([native, native.parent, cases, "--shutter-reload", tmp], check=True)
        manifest, = Path(tmp).glob("take-*/manifest.jsonl")
        frames = [json.loads(row) for row in manifest.read_text(encoding="utf8").splitlines()]
        if len(frames) != 3:
            raise RuntimeError(f"Wrong capture count {len(frames)}")
        for i, row in enumerate(frames):
            depth = i != 1
            files = ["linear.exr"] if depth else ["left.png", "right.png"]
            if (row["frame"] != i or row["layers"] != 2 or row.get("depthMeters") != depth
                    or row.get("files") != files or row.get("status") != "written"):
                raise RuntimeError(f"Stale exposure metadata {row}")
            if any(not (manifest.parent / row["path"] / name).stat().st_size for name in files):
                raise RuntimeError("Empty exposure artifact")
        print("Retired same-slot EXR with Z, stereo PNG, EXR with Z")


if __name__ == "__main__":
    check(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve())
