"""Compare actual relocated packages, fixed solver counters and both eyes at both saved times."""
import argparse
import json
from pathlib import Path
import re

from provider_cost import loads, require


def digest(value):
    return isinstance(value, str) and re.fullmatch("[0-9a-f]{64}", value)


def compare_packages(samples):
    require(len(samples) == 3 and {r["build"] for r in samples} == {"MODULE", "BUILTIN", "NONE"},
            "Need three registrations of the same programs")
    table = {r["build"]: r for r in samples}
    module, builtin, excluded = (table[k] for k in ("MODULE", "BUILTIN", "NONE"))
    require(all(digest(item["player"]) for item in samples), "Missing player fingerprint")
    require(module["static"] == builtin["static"] == excluded["static"], "Different inactive outputs or files")
    require(module["active"] == builtin["active"], "Different solver outputs or files")
    source = module["active"]["source"]
    require(source != module["static"]["source"] and
            excluded["active"] == dict(source=source, refused=True), "Excluded solver admission changed")
    expected = {f"f{i:06}{eye}.png" for i in (0, 11) for eye in ("", "-right")}
    for mode, key in (("inactive", "static"), ("direct", "active")):
        sample = module[key]
        require(sample["mode"] == mode and digest(sample["source"]) and digest(sample["content"]),
                f"Invalid {mode} installation")
        eyes = sample["eyes"]
        require(eyes.keys() == expected and all(map(digest, eyes.values())) and
                all(eyes[f"f{i:06}.png"] != eyes[f"f{i:06}-right.png"] for i in (0, 11)),
                f"Missing {mode} stereo samples")
        counters = re.fullmatch(r"physics steps=(\d+) .+ errors=0 warnings=0 sdk_submits=(\d+)", sample["counters"])
        require(counters and all((int(v) > 0) == (mode == "direct") for v in counters.groups()),
                f"Wrong {mode} solver traffic")
    return dict(players={k: row["player"] for k, row in table.items()},
                static=module["static"], active=module["active"], refused=excluded["active"])


def read(path):
    text = path.read_text(encoding="utf8")
    lines = re.findall(r"^(?:\d+: )?solver_install (.+)$", text, re.MULTILINE)
    require(len(lines) == 1, f"Missing or duplicate installation report in {path}")
    data = json.loads(lines[0])
    require(f'PASS installed solver {data["build"]}' in text, f"Incomplete test in {path}")
    return data


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", nargs=3, type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--verify", action="store_true")
    args = parser.parse_args()
    data = compare_packages([read(path) for path in args.logs])
    data["logs"] = [loads.sha(path) for path in args.logs]
    if args.verify:
        require(loads.read(args.out) == data, "Package observations changed")
    else:
        args.out.write_text(json.dumps(data, indent=2) + "\n", encoding="utf8")
    print("All three inactive packages and both direct packages matched at frames 0 and 11 in both eyes")
