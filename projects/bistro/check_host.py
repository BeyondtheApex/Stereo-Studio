"""Check all requested binary readbacks on the same native plan with frozen executables."""
import argparse
import json
from pathlib import Path
import re

import numpy as np

from accept import load_pixels, require
from bake import digest
from bench_host import verified
from metrics import read_json
from run import render


def check(root, plan, tag, players, **options):
    root = root.resolve()
    if not all(re.fullmatch(r"[a-zA-Z0-9_-]+", k) for k in (plan, tag)):
        raise ValueError("Invalid plan or tag")
    package = root / "package"
    settings = read_json(package / (plan + ".settings.json"))
    require(not settings["fsr"] and settings["entry"] in ("pipeline", "probe-geometry"), "Use a native plan")
    outputs = [o["name"] for o in read_json(package / (plan + ".ir.json"))["outputs"] if o["readback"]]
    require(outputs and len(players) >= 2, "Expected readbacks and at least two hosts")
    names = [f"{tag}-{i}" for i in range(len(players))]
    require(all(not (root / "runs" / name).exists() for name in names), "Use a fresh run tag")
    dest = root / "runs" / tag
    dest.mkdir(parents=True, exist_ok=False)
    reference = None
    runs = []
    for name, player in zip(names, players, strict=True):
        path = render(root, plan, name, player=player, validate=True, **options)
        identity, report = verified(path, digest(player), True)
        cfg = report["config"]
        hashes = {}
        for frame in cfg["capture"]:
            for key in outputs:
                file = path / f"{frame}-{key}.bin"
                require(file.stat().st_size > 0, file)
                hashes[file.name] = digest(file)
            if "image" in outputs:
                p = load_pixels(path, frame)
                require(np.all(p.std((1, 2, 3)) > 9), f"{name} empty view at {frame}")
                if len(p) == 2:
                    require(np.abs(p[0].astype(np.int16)-p[1]).mean() > .5, f"{name} identical views at {frame}")
        evidence = dict(workload=identity, readbacks=hashes)
        runs.append(dict(run=name, player=cfg["playerSha256"], evidence=evidence))
        (dest / "evidence.json").write_text(json.dumps(runs, indent=2) + "\n")
        if reference is None:
            reference = evidence
        if reference != evidence:
            changed = [file for file, sha in hashes.items() if reference["readbacks"].get(file) != sha]
            raise ValueError(f"{name} changed inputs, work or readbacks {changed}")
    print(tag, len(players), "hosts,", len(reference["readbacks"]), "matching readbacks")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("plan")
    parser.add_argument("tag")
    parser.add_argument("players", type=Path, nargs="+")
    parser.add_argument("--frames", type=int, default=48)
    parser.add_argument("--warmup", type=int, default=0)
    parser.add_argument("--camera", default="route")
    parser.add_argument("--capture", default="last")
    parser.add_argument("--cut", type=int)
    parser.add_argument("--after", default="counter")
    parser.add_argument("--disable", nargs="*", default=[])
    check(**vars(parser.parse_args()))
