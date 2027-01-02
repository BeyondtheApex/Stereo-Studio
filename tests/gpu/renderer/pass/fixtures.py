"""Package metadata shared by the renderer and launcher integration tests."""
import hashlib
import json
from pathlib import Path


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf8")


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def declaration(name, named):
    mode = {"pigment": "single", "glaze": "single", "common": "independent"}.get(name, "batch")
    entry = "studioSubmitPass" if name in ("prism", "relay", "echo") else "studioRenderPass"
    required = ["synchronization2"]
    if name == "prism":
        required.extend(["D3D12_RESOURCE", "D3D12_FENCE"])
    if name in ("relay", "echo"):
        required.extend(["OPAQUE_WIN32_MEMORY", "OPAQUE_WIN32_TIMELINE"])
    contract, config = {"duet": (18, 3), "echo": (19, 2)}.get(name, (17, 2)) if named else (17, 2)
    return dict(name=name, abi=1, entry=entry + ("ByName" if named else ""), contract=contract,
                configVersion=config, requires=required, failure="reject",
                views=dict(mode=mode, maxBatch=2 if mode == "batch" else 1, history=name != "common"))


def package(root: Path, name: str, binary: Path, version="v1"):
    meta = dict(format="studio-render-pass", version=1, platform="windows", architecture="x64",
                implementation=version, library=dict(file=name + ".dll", sha256=sha(binary)), dependencies=[])
    if name == "suite":
        meta.update(version=2, passes=[declaration(key, True) for key in ("pigment", "glaze", "duet", "relay", "echo")])
    else:
        meta.update(declaration(name, False))
    write(root / "filters" / name / "pass.json", meta)
    return meta
