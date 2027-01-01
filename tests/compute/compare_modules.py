"""Build the same public fixtures at two revisions and compare actual delivery bytes.

Run once with --source pointing at the reference checkout, then supply that
output as --reference on the candidate run. Use the same build fixtures,
Slang version and environment. This measures binary equivalence, not speed.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess


ROOT = Path(__file__).resolve().parents[2]


def cases(build):
    for name in ["buffers", "geometry", "images", "texels", "indirect", "image_scene",
                 "packed", "native/records", "native/mixed"]:
        yield name, Path(name).name, {}
    yield "bandwidth", "bandwidth", {"capacity": 131}
    for mode in ["indexed", "arrays"]:
        yield "batches", "batches-"+mode, {"mode": mode}
    for layout in ["array", "buffer"]:
        yield "texture_bandwidth", "texture-"+layout, {
            "settings": dict(layout=layout, width=73, height=17, layers=2)}
    common = dict(rows=65, capacity=65, sample="presented")
    for published in [False, True]:
        yield "physical", f"physical-{int(published)}", {"settings": dict(common, published=published)}
    outputs = json.loads((build / "gpu-cases/extra.ir.json").read_bytes())["outputs"]
    views = [["head", "left"], ["head", "right"], ["tripod", "center"]]
    for count in range(4):
        settings = dict(common, outputs=outputs, views=views[:count]) if count else common
        yield "physical_visibility", f"vis{count}", dict(settings=settings, visibleCapacity=65)
    for mode in ["default", "ease", "off", "rigid", "fluid"]:
        yield "presentation", "pres-"+mode, {"settings": dict(common, mode=mode)}
    source = json.loads(subprocess.check_output([build / "bin/studio_retarget.exe", "--describe"]))
    for mode in ["track", "constant", "reference", "proper"]:
        options = dict(mode="track", axis="proper") if mode == "proper" else dict(mode=mode)
        yield "native/joint_world", "joint-"+mode, dict(
            settings=dict(common, source=source, **options), case="extra")


def hashes(root):
    entries = sorted(root.glob("*.ir.json"))
    modules = sorted((root / ".studio/compute").glob("*.spv"))
    blobs = sorted((root / ".studio/compute").glob("*.bin"))
    if not entries or not modules:
        raise ValueError(f"Incomplete comparison data in {root}")
    results = {}
    for file in [*entries, *modules, *blobs, root / "sampling.inc"]:
        digest = hashlib.sha256(file.read_bytes()).hexdigest()
        if file.suffix in (".spv", ".bin") and digest != file.stem:
            raise ValueError(f"Damaged compiled artifact {file}")
        results[file.relative_to(root).as_posix()] = digest
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=ROOT)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--reference", type=Path)
    parser.add_argument("--node", default="node")
    args = parser.parse_args()
    reference = hashes(args.reference.resolve()) if args.reference else None
    source, output = args.source.resolve(), args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    inputs = output / "inputs"
    inputs.mkdir()
    tool = [args.node, source / "authoring/build.mjs"]
    for fixture, name, assets in cases(args.build.resolve()):
        print(name, flush=True)
        entry = source / "tests" / (fixture if "/" in fixture else "compute/"+fixture)
        cmd = [*tool, entry.with_suffix(".ts"), "--out", output / (name+".ir.json")]
        for key, value in assets.items():
            path = inputs / f"{name}-{key}.txt"
            path.write_text(value if isinstance(value, str) else json.dumps(value), encoding="utf8")
            cmd.extend(["--asset", f"{key}={path}"])
        with (output / (name+".log")).open("wb") as log:
            subprocess.run(cmd, cwd=source, stdout=log, stderr=subprocess.STDOUT, check=True)
    subprocess.run([*tool, "--embed-sampling", output / "sampling.inc"], cwd=source, check=True)
    actual = hashes(output)
    report = {"sha256": actual}
    if reference is not None:
        report["reference"] = reference
        report["changed"] = sorted(k for k in reference.keys() | actual.keys() if reference.get(k) != actual.get(k))
    (output / "results.json").write_text(json.dumps(report, indent=2), encoding="utf8")
    if report.get("changed"):
        raise ValueError("Different result files: " + ", ".join(report["changed"]))
    print("Matched" if reference else "Recorded", len(actual), "IR, shader and data files")


if __name__ == "__main__":
    main()
