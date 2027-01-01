"""Compare the common single-level cases from two completed CTest builds."""
from pathlib import Path
import argparse
import hashlib
import json

CASES = {
    "standard-plans": ("Mixed", "Live", "ProducerA", "ProducerB"),
    "visibility-plans": ("Visibility",),
    "table-plans": ("Direct", "Small", "Swap16", "Swap256", "Tables", "Wide"),
}


def stages(tree):
    if isinstance(tree, dict):
        if "entry" in tree and "module" in tree:
            yield tree["entry"], tree["module"]
        for item in tree.values():
            yield from stages(item)
    if isinstance(tree, list):
        for item in tree:
            yield from stages(item)


def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("before", type=Path)
    args.add_argument("after", type=Path)
    args.add_argument("--out", type=Path)
    config = args.parse_args()
    if config.before.samefile(config.after):
        raise ValueError("Use separate baseline and candidate builds")
    cases = {}
    all_entries = set()
    for folder, names in CASES.items():
        for name in names:
            relative = f"{folder}/{name}.ir.json"
            old, new = (root / relative for root in (config.before, config.after))
            a, b = (json.loads(item.read_bytes()) for item in (old, new))
            if a != b:
                raise ValueError(f"Single-level plan changed in {relative}")
            entries = list(stages(a))
            all_entries.update(entries)
            for entry, key in set(entries):
                if len(key) != 64 or any(ch not in "0123456789abcdef" for ch in key):
                    raise ValueError(f"Invalid shader digest {relative}/{entry}")
                for doc in (old, new):
                    module = doc.parent / ".studio" / "renderer" / f"{key}.spv"
                    if hashlib.sha256(module.read_bytes()).hexdigest() != key:
                        raise ValueError(f"SPIR-V changed for {entry} in {doc}")
            cases[relative] = dict(count=len(entries), stages=sorted(set(entries)))
    count = sum(record["count"] for record in cases.values())
    if not count:
        raise ValueError("No graphics or compute entries checked")
    print(f"Matched {len(cases)} plans, {count} stage uses and {len(all_entries)} distinct entry modules")
    if config.out:
        config.out.write_text(json.dumps(cases, indent=2)+"\n", encoding="utf8")


if __name__ == "__main__":
    main()
