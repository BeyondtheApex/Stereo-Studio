"""Observe allocation, process and adapter memory separately during page replacement."""
import argparse
import csv
import json
from pathlib import Path
import sys

from run import artifacts, digest, dump, execute, IMAGES, require


def inspect(folder, route, images):
    raw = folder / "memory.csv"
    log = folder / "run.log"
    text = log.read_text(encoding="utf8", errors="replace")
    frames = IMAGES.findall(text)
    expected = [("0", images[0]), ("63", images[1])]
    expected += [("0", images[0]), ("64", images[2]), ("63", images[1])] * 5
    require(frames == expected, "Changed image across size or publication strategies")
    count = 479 if route == "sparse" else 6224
    require(f"generations=6 transactions=5 frames=389 pages={count}" in text, "Changed workload")
    with raw.open(newline="", encoding="utf8") as src:
        rows = [{k:v if k == "point" else int(v) for k,v in row.items()} for row in csv.DictReader(src)]
    order = [(0, "empty")]
    for i in range(1,7):
        if i > 1:
            order.append((i, "overlap"))
        order.extend((i, tag) for tag in ("installed", "pass1", "pass2", "pass3", "pass4", "ready"))
    order.append((6, "released"))
    require(order == [(r["generation"], r["point"]) for r in rows], "Missing generation or sample")
    fields = list(rows[0])[2:]
    ready = {}
    for row in rows:
        require(row["allocation_bytes"] <= row["block_bytes"] and row["adapter_resident"] > 0 and
                row["process_private"] > 0 and row["process_ws"] > 0 and row["local_budget"] > 0,
                "Unavailable memory counter")
        if row["point"] in ("pass3", "pass4", "ready"):
            key = "small" if row["generation"] % 2 else "large"
            value = (row["allocations"], row["allocation_bytes"])
            require(ready.setdefault(key, value) == value, "Allocations increased after warmup")
    require(rows[-1]["allocations"] == rows[-1]["allocation_bytes"] == 0, "Non-retired allocation")
    return dict(samples=len(rows), pages=count, ready=ready,
                high={k:max(row[k] for row in rows) for k in fields}, released=rows[-1],
                csv=digest(raw), log=digest(log))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ("exe", "verified", "out"):
        p.add_argument("--"+name, required=True, type=Path)
    args = p.parse_args()
    exe, proof = args.exe.resolve(strict=True), args.verified.resolve(strict=True)
    out = args.out.resolve()
    source = proof / "inputs"
    doc = json.loads((proof / "verification.json").read_bytes())
    require(doc["artifacts"] == artifacts(source), "Changed plans or shaders")
    result = dict(binary=digest(exe), inputs=doc["artifacts"], runs={})
    out.mkdir(parents=True)
    images = None
    for mode in ("verify", "memory"):
        group = result["runs"][mode] = {}
        for route in ("sparse", "full"):
            folder = out / (mode+"-"+route)
            text = execute([exe, source/"Indexed.ir.json", source/"Wider.ir.json", route, mode, folder/"memory.csv"],
                           folder, mode)
            if text is None:
                sys.exit(77)
            device, = [s.split(" validation=")[0] for s in text.splitlines() if s.startswith("device=")]
            require(device == doc["verify"]["update"]["device"], "Wrong device")
            if images is None:
                images = result["images"] = [h for _,h in IMAGES.findall(text)[:4] if h]
                require(len(images) == 4 and images[0] == images[2] == doc["verify"]["update"]["pixels"][0],
                        "Initial digest mismatch")
                images.pop(2)
            group[route] = inspect(folder, route, images)
            print(mode, route, group[route]["high"], flush=True)
        require(group["sparse"]["ready"] == group["full"]["ready"], "Changed fully populated slot sizes")
    require(result["binary"] == digest(exe) and result["inputs"] == artifacts(source), "Changed evidence")
    dump(out / "summary.json", result)


if __name__ == "__main__":
    main()
