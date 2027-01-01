"""Package metadata shared by the renderer and launcher integration tests."""
import hashlib
import json
from pathlib import Path


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf8")


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def package(root: Path, name: str, binary: Path, version="v1"):
    mode = {"pigment": "single", "duet": "batch", "common": "independent", "prism": "batch", "relay": "batch"}[name]
    write(root / "filters" / name / "pass.json", dict(
        format="studio-render-pass", version=1, name=name, abi=1, entry="studioSubmitPass" if name in ("prism", "relay") else "studioRenderPass",
        contract=17, configVersion=2, platform="windows", architecture="x64",
        implementation=version, library=dict(file=name + ".dll", sha256=sha(binary)), dependencies=[],
        views=dict(mode=mode, maxBatch=2 if mode == "batch" else 1, history=name != "common"),
        requires=(["synchronization2", "D3D12_RESOURCE", "D3D12_FENCE"] if name == "prism"
                  else ["synchronization2", "OPAQUE_WIN32_MEMORY", "OPAQUE_WIN32_TIMELINE"] if name == "relay"
                  else ["synchronization2"]), failure="reject"))
