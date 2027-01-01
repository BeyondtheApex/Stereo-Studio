"""Build a content-checked local package. No redistribution of SDK binaries."""
import argparse
from pathlib import Path
import hashlib
import json
import shutil

def package(root: Path, binary: Path, library: Path):
    dest = root / "fsr"
    dest.mkdir(parents=True, exist_ok=True)
    def copy(file):
        sha = hashlib.sha256(file.read_bytes()).hexdigest()
        target = dest / file.name
        if not target.exists() or hashlib.sha256(target.read_bytes()).hexdigest() != sha:
            shutil.copyfile(file, target)
        return {"file": file.name, "sha256": sha}
    data = dict(format="studio-render-pass", version=1, name="fsr4", abi=1, entry="studioSubmitPass",
                contract=1, configVersion=1, platform="windows", architecture="x64",
                implementation="dx12-2.4.0", library=copy(binary), dependencies=[copy(library)],
                views=dict(mode="single", maxBatch=1, history=True),
                requires=["synchronization2", "D3D12_RESOURCE", "D3D12_FENCE"], failure="reject")
    sdk=library.resolve().parents[3]
    for path in (sdk/"docs/license.md",sdk/"3rdpartynotice.md"):
        shutil.copyfile(path,dest/path.name)
    (dest / "pass.json").write_text(json.dumps(data, indent=2) + "\n")

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ["root", "binary", "library"]:
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    package(args.root, args.binary, args.library)
