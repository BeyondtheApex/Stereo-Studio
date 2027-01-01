"""Use the cold character importer, not a parallel mesh parser, for layout checks."""
from pathlib import Path
import argparse
import hashlib
import json
import subprocess


def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("--inspect", required=True, type=Path)
    args.add_argument("--write-layout", action="store_true")
    args.add_argument("--node", default="node")
    args.add_argument("--exe", type=Path)
    args.add_argument("--player-templates", type=Path, help="Check the installed player uses the same skin shader")
    args.add_argument("--out", type=Path)
    options = args.parse_args()
    here = Path(__file__).resolve().parent
    engine = here.parents[2]
    asset = engine / "assets/characters/studio.glb"
    expected = subprocess.check_output([options.inspect, "--ts", asset, asset],
                                       text=True, encoding="utf8", timeout=30)
    layout = here / "Studio.ts"
    if options.write_layout:
        layout.write_text(expected, encoding="utf8", newline="\n")
        ensemble = subprocess.check_output([options.inspect, "--ts", *[asset]*16],
                                           text=True, encoding="utf8", timeout=30)
        (here/"Studio16.ts").write_text(ensemble, encoding="utf8", newline="\n")
        return
    if layout.read_text(encoding="utf8") != expected:
        raise ValueError("Stale character layout. Inspect the import and rerun with --write-layout.")
    single = json.loads(subprocess.check_output([options.inspect, asset], timeout=30))
    shared = json.loads(subprocess.check_output([options.inspect, asset, asset], timeout=30))
    if (len(single["actors"]) != 1 or len(shared["actors"]) != 2 or
            single["bytes"]["rest"] != shared["bytes"]["rest"] or
            single["bytes"]["jointWorld"]*2 != shared["bytes"]["jointWorld"]):
        raise ValueError("Cold import duplicated immutable geometry or lost independent poses")
    for bad in ([], ["--ts"], [asset, here / "missing.glb"]):
        attempt = subprocess.run([options.inspect, *bad], capture_output=True, timeout=30)
        if attempt.returncode == 0 or attempt.stdout:
            raise ValueError("Invalid import yielded a partial or successful description")
    if not options.exe or not options.out:
        args.error("--exe and --out are required for verification")
    folder = options.out.resolve()
    folder.mkdir(parents=True, exist_ok=True)
    for name, flags in (("World", ["--runtime", here / "World.ts"]),
                        ("Plain", ["--renderer", here / "Plain.ts", "--shaders", here / "shaders.json"]),
                        ("Mixed", ["--renderer", here / "Mixed.ts", "--shaders", here / "shaders.json"])):
        subprocess.run([options.node, engine / "authoring/build.mjs", *flags, "--out", folder / f"{name}.ir.json"],
                       cwd=folder, check=True, timeout=80)
    manifest = json.loads((folder / "Mixed.ir.json").read_text(encoding="utf8"))
    graph = manifest["pipelines"][0]["graph"]
    active = [s["name"] for s in graph["steps"]]
    if active[:2] != ["cast.skin", "place"] or len(active) != 11:
        raise ValueError(f"Unexpected skin, pose, shadow, depth or coverage passes {active}")
    if options.player_templates:
        player = json.loads(options.player_templates.read_bytes())["entries"]["skin"]
        kernel = graph["steps"][0]["kernel"]
        if (player["module"], player["entry"]) != (kernel["module"], kernel["entry"]):
            raise ValueError("Player and standard character skin entries differ")
        for root in (folder, options.player_templates.parent):
            path = root / ".studio" / "renderer" / (kernel["module"] + ".spv")
            if hashlib.sha256(path.read_bytes()).hexdigest() != kernel["module"]:
                raise ValueError(f"Incorrect skin module content {path}")
        print("Shared player and independent skin module", kernel["module"])
    for draw in graph["steps"][2:]:
        samplers = [p.get("sampler") for p in draw["fragment"]["args"] if p["access"] == "sampler"]
        if samplers != ["trilinear-repeat"]:
            raise ValueError(f"Unexpected sampler in {draw['name']} {samplers}")
    subprocess.run([options.exe.resolve(), folder, asset], cwd=folder, check=True, timeout=70)
    for output in graph["outputs"]:
        if not output["readback"]:
            raise ValueError("Test omitted a diagnostic readback")
        output["readback"] = False
    (folder / "Timed.ir.json").write_text(json.dumps(manifest, indent=2)+"\n", encoding="utf8")


if __name__ == "__main__":
    main()
