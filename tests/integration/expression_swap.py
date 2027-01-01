"""Replace a morph asset without changing the published score or the body animation."""
import argparse
import hashlib
import json
from pathlib import Path
import tempfile

from body_targets import ROOT, run


def test(folder, player, node):
    scene = json.loads((ROOT / "authoring/studio.ir.json").read_bytes())
    mesh = json.loads((ROOT / "tests/character/morphs.gltf").read_bytes())
    # The old asset's packed weight clips describe two targets. Use the
    # independent body and expression tracks from the score for both imports.
    mesh.pop("animations")
    asset = folder / "face.gltf"
    package = folder / "face.ir.json"
    scene["skeleton"] = dict(asset=asset.name,
        bones=[dict(joint="Joint", mode="additive",
                    keys=[dict(t=0, value=[0, 0, 0, 1]), dict(t=2, value=[0, 1, 0, 3])])],
        expressions=[dict(target="Raise", optional=True, keys=[dict(t=0, value=0), dict(t=2, value=1)]),
                     dict(target="Tuck", mode="additive", keys=[dict(t=0, value=.15), dict(t=2, value=.4)])])
    package.write_text(json.dumps(scene), encoding="utf8")
    run(node, "authoring/build.mjs", "--verify", package)
    previous = json.dumps(mesh)
    shape = mesh["meshes"][0]
    for values in (mesh["nodes"][1]["weights"], shape["weights"], shape["extras"]["targetNames"],
                   shape["primitives"][0]["targets"]):
        del values[0]
    removed = json.dumps(mesh)

    def capture(label, contents, program=package, reject=None):
        asset.write_text(contents, encoding="utf8")
        report = folder / (label + ".csv")
        log = run(player, "--headless", "--program", program, "--size", "320x180", "--shadow", "256",
                  "--validate", "--fps", "60", "--rate", "120", "--frames", "7",
                  "--actors", report, "--sequence", folder / label, "--no-capture", reject=reject)
        (folder / (label + ".log")).write_text(log, encoding="utf8")
        if reject:
            return
        assert 'Vulkan errors=0 warnings=0' in log and 'presented=7 ' in log
        assert ('optional_expressions_missing=["Raise"]' in log) == (contents == removed)
        photos = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in (folder / label).glob("*.png")}
        assert len(photos) == 14
        return report.read_bytes(), photos

    body, original = capture("whole", previous)
    same, partial = capture("reduced", removed)
    assert same == body and original.keys() == partial.keys()
    for suffix in ("", "-right"):
        assert any(original[f"f{i:06d}{suffix}.png"] != partial[f"f{i:06d}{suffix}.png"] for i in range(7))
    assert capture("restored", previous) == (body, original)
    del scene["skeleton"]["expressions"][0]["optional"]
    strict = folder / "required.ir.json"
    strict.write_text(json.dumps(scene), encoding="utf8")
    capture("required", removed, strict, "unknown expression 'Raise'")
    print("Replaced Raise and moved Tuck to slot zero. Body unchanged. Restored all 14 photos.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--studio", type=Path, required=True)
    parser.add_argument("--node", default="node")
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    if args.out:
        args.out.mkdir(parents=True)
        test(args.out.resolve(), args.studio.resolve(), args.node)
    else:
        with tempfile.TemporaryDirectory(prefix="studio-morph-") as folder:
            test(Path(folder), args.studio.resolve(), args.node)
