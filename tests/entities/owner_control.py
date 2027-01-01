"""Check the actor CSV byte for byte, then isolate rendering with the audit disabled."""
import argparse
from copy import deepcopy
import csv
from pathlib import Path
import subprocess

import stream_scale as scale
from stream_scale import runtime, w, write

FRAMES = 256


def without_actor_log(data):
    # This control cannot certify individual poses. Its oracle must hold a
    # full instrumented comparison of all calibrations and both final images.
    w.require(data["kind"] == "asset-transition" and all(v["poses"] for v in data["work"].values()),
              "No full actor witness for the owner control")
    data["kind"] = "asset-owner-control"
    for item in data["work"].values():
        item["poses"] = None


def signature(folder, count):
    actors = folder / "actors.csv"
    with actors.open(encoding="utf8", newline="") as file:
        table = csv.DictReader(file)
        ticks = set()
        rows = 0
        for row in table:
            w.require(None not in row and None not in row.values() and int(row["frame"]) == rows // count,
                      "Malformed or missing actor record")
            ticks.add(int(row["tick"]))
            rows += 1
    w.require(rows == count * FRAMES and len(ticks) == FRAMES, "Moving actor control is incomplete")
    log = (folder / "playback.log").read_text(encoding="utf8")
    w.require("Vulkan errors=0 warnings=0" in log and "physics=inactive" in log and "validation=1" in log and
              "raster_samples=4 depth_resolve=min" in log and
              "start extent=1920x1080x2 shadow=1024 rate=120 " in log, "Wrong moving control")
    return {name:w.sha(folder / name) for name in ("actors.csv", "active.png", "active-right.png")}


def validate(out, data, proof):
    w.require(proof["kind"] == "asset-owner-control" and not any(v["poses"] for v in proof["work"].values()),
              "Owner cost must be measured separately from the logged workload")
    w.require(all(proof[k] == v for k,v in data.items() if k != "runs"), "Owner control inputs changed")
    expected = [(0,case,role) for case,_ in scale.CASES for role in ("base","candidate","installed")]
    w.require(expected == [(v["turn"],v["case"],v["role"]) for v in proof["runs"]], "Missing owner control")
    for row in scale.inspect(out, proof):
        case, role = row["case"], row["role"]
        w.require(signature(out / f"moving-{case}-{role}", 2 if case=="cast" else 16) == proof["actors"][case],
                  "Actor output or final image changed")
        if role != "base":
            w.require(all(edit.get("reused_document") == "1" for edit in row["activations"]),
                      "An unchanged watched source was recompiled")


def verify(out, data):
    validate(out, data, w.read(out / "owner.json"))
    return w.sha(out / "owner.json")


def controls(out, data):
    actual = w.read(out / "owner.json")
    failures = {}
    for fault in ("wrong-scope","omitted-side","wrong-artifact","changed-actor","changed-eye"):
        altered = deepcopy(actual)
        if fault=="wrong-scope":
            altered["kind"]="asset-transition"
        elif fault=="omitted-side":
            altered["runs"].pop()
        elif fault=="wrong-artifact":
            altered["verification"]="0"*64
        else:
            field="actors.csv" if fault=="changed-actor" else "active-right.png"
            altered["actors"]["cast"][field]="0"*64
        try:
            validate(out,data,altered)
        except ValueError as failure:
            failures[fault]=str(failure)
        else:
            raise ValueError("Accepted a changed owner proof: "+fault)
    return failures


def main():
    import scene_stream as replay
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--verified", type=Path, required=True)
    p.add_argument("--out", type=Path, required=True)
    args = p.parse_args()
    source = args.verified.resolve(strict=True)
    out = args.out.resolve()
    proof = w.read(source / "verification.json")
    paths = replay.validate(source, proof)
    proof.update(verified=str(source),verification=w.sha(source/"verification.json"),runs=[],actors={})
    without_actor_log(proof)
    out.mkdir(parents=True,exist_ok=False)
    workload = {k:w.validate(folder) for k,(_,folder) in paths.items()}
    for case,n in scale.CASES:
        for role,(exe,folder) in paths.items():
            target = out / f"moving-{case}-{role}"
            target.mkdir()
            plan = workload[role]["cases"][case]
            job = [str(exe),"--program",str(folder / plan["path"]),"--headless","--validate","--no-capture",
                   "--size","1920x1080","--shadow","1024","--rate","120","--fps","90","--workers","4",
                   "--parallel-frame","--frames",str(FRAMES),"--actors",str(target / "actors.csv"),
                   "--shot",str(target / "active.png")]
            with (target / "playback.log").open("w",encoding="utf8") as log:
                subprocess.run(job,stdout=log,stderr=subprocess.STDOUT,env=runtime("verify"),check=True,timeout=180)
            result = signature(target,plan["roles"])
            w.require(proof["actors"].setdefault(case,result)==result, "Actor CSV or moving image differs")
            replay.activation(out,workload,paths,proof,0,case,n,role,"verify")
    write(out / "owner.json",proof)
    expected = {k:v for k,v in proof.items() if k not in ("actors","runs")}
    verify(out,expected)
    write(out / "controls.json",controls(out,expected))
    replay.validate(source,w.read(source / "verification.json"))
    print("Moving actor CSV files and both images match. Owner control verified.")


if __name__=="__main__":
    main()
