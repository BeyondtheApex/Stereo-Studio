"""Check released providers and alpha-test modules against frozen stereo startup images.

Run separately from single-difference startup timing. The executable is held fixed
while the complete deployment restores its own provider and two cutout shaders.
"""
import argparse
from pathlib import Path

from installed_startup import FRAMES, capture, dump, inspect, invocation
from performance import players
from workloads import identity, read, require, sha, validate


def packages(pin, release, baseline):
    a, b = players.player(pin), players.player(release)
    players.check_components(dict(A=baseline, B=baseline, C=a), None)
    manifest = "spv/templates.json"
    old, full = (read(p.parent / manifest)["entries"] for p in (pin, release))
    extra = {"shadowCutoutVertex", "shadowCutoutDepth"}
    require(full.keys() - old.keys() == extra and all(full.get(k) == v for k, v in old.items()),
            "Package changed ordinary shader entries or omitted cutout modules")
    modules = {f"spv/.studio/renderer/{full[k]['module']}.spv" for k in extra}
    require(len(modules) == 2 and set(b) - set(a) == modules and
            {k for k in a if b.get(k) != a[k]} == {players.PROVIDER, manifest},
            "Expected identical executable and SDK with the release provider and cutout modules")
    return dict(pin=a, release=b)


def run(args):
    root, baseline, frozen = (p.resolve() for p in (args.out, args.baseline, args.frozen))
    binaries = dict(pin=args.pin.resolve(), release=args.release.resolve())
    plan = validate(frozen)
    ref = read(baseline / "manifest.json")
    expected = read(baseline / "verified.json")
    require(expected["manifest"] == sha(baseline / "manifest.json") and ref["workload"] == identity(plan)
            and ref["frames"] == FRAMES and set(ref["args"]["cases"]) == {"rigid", "mixed", "cast", "cast-16"},
            "Unexpected startup reference")
    data = dict(players=packages(*binaries.values(), ref["players"]["A"]),
                reference=sha(baseline / "verified.json"), workload=identity(plan), witnesses={})
    if not args.verify:
        root.mkdir(parents=True, exist_ok=False)
        for k, digest in plan["inputs"].items():
            players.copy_checked(frozen / k, root / k, digest)
    require(all(sha(root / k) == digest for k, digest in plan["inputs"].items()), "Changed input")
    settings = plan["settings"]
    extent = list(map(int, settings["size"].split("x")))
    for case in ref["args"]["cases"]:
        cfg = plan["cases"][case]
        source = root / cfg["path"]
        for tag, exe in binaries.items():
            folder = root / f"{case}-{tag}"
            argv = invocation(exe, source, folder, cfg, settings, True)
            if not args.verify:
                capture(argv, root, folder)
            record = read(folder / "host.json")
            require(record["argv"] == argv, f"Changed invocation for {folder.name}")
            proof, eyes, *_ = inspect(folder, cfg, extent, record["host"], source, "C", True)
            original = expected["results"][case]
            require(proof == original["proof"] and eyes == original["eyes"],
                    f"Changed startup sequence or stereo witness for {folder.name}")
            hashes = {k: sha(folder / k) for k in ("host.json", "frame.csv", "stdout.log")}
            data["witnesses"][folder.name] = dict(proof=proof, eyes=eyes, hashes=hashes)
            print(folder.name, *eyes, flush=True)
    require(data["players"] == packages(*binaries.values(), ref["players"]["A"]), "Deployment changed")
    if args.verify:
        require(read(root / "verified.json") == data, "Witness hashes changed")
    else:
        dump(root / "verified.json", data)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    for key in ("out", "baseline", "frozen", "pin", "release"):
        cli.add_argument("--" + key, type=Path, required=True)
    cli.add_argument("--verify", action="store_true")
    run(cli.parse_args())
