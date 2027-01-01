"""Record or recheck standard renderer timings and summarize process quantiles."""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
from datetime import datetime, timezone
from pathlib import Path
from statistics import median

from measure import GROUPS, KEYS, SIDES, parse_log, run

DELTA = "pairedCandidateMinusReference"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def inputs(prepared):
    return {p.relative_to(prepared).as_posix(): digest(p) for p in sorted(prepared.rglob("*"))
            if p.is_file() and p.suffix in (".spv", ".json") and p.name != "summary.json"}


def record(exe, archive, prepared, rounds, groups):
    sdk = str(Path(os.environ["VULKAN_SDK"]) / "Bin")
    os.environ["PATH"] = sdk + os.pathsep + os.environ["PATH"]
    os.environ["VK_ADD_LAYER_PATH"] = sdk
    frozen = inputs(prepared)
    exe_sha = digest(exe)
    start = datetime.now(timezone.utc).isoformat()
    try:
        rev = subprocess.check_output(["git", "rev-parse", "HEAD"], encoding="utf8").strip()
        if subprocess.check_output(["git", "status", "--porcelain"]):
            rev += "-dirty"
    except (FileNotFoundError, subprocess.CalledProcessError):
        rev = None
    archive.mkdir(parents=True)
    for i in range(rounds):
        order = tuple(groups)
        for group in order if i % 2 == 0 else order[::-1]:
            for case in groups[group]:
                folder = archive / f"run{i+1:02d}" / group / case
                folder.mkdir(parents=True)
                src = prepared / group / case
                check = src / "validation.log"
                assert "stereo images agree before and after" in check.read_text(encoding="utf8")
                shutil.copyfile(check, folder / check.name)
                run(case, src, exe, True, folder)
    assert frozen == inputs(prepared) and exe_sha == digest(exe)
    meta = {"start": start, "stop": datetime.now(timezone.utc).isoformat(),
            "source": rev, "executable": exe_sha, "plans": frozen, "rounds": rounds, "groups": groups}
    (archive / "manifest.json").write_text(json.dumps(meta, indent=2) + "\n", encoding="utf8")


def check_run(folder, prepared):
    log = (folder / "timing.log").read_text(encoding="utf8")
    report = json.loads((folder / "summary.json").read_bytes())
    assert report["case"] == folder.name
    assert report["pairs"] == 65 and report["warm"] == 8
    assert "validation=0" in log and "stereo images agree before and after" in log
    check = (folder / "validation.log").read_text(encoding="utf8")
    assert "validation=1" in check and "stereo images agree before and after" in check
    def device(text):
        return next(row.split(" validation=")[0] for row in text.splitlines() if row.startswith("device="))
    assert device(log) == device(check)
    updates = int(folder.name.split("_")[-1]) if folder.name.startswith("maps") else 0
    for side in SIDES:
        assert report["budgets"][side]["steadyDescriptorWrites"] == updates
    assert report == parse_log(folder.name, prepared, log)
    return dict(report, device=device(log))


def summarize(entries):
    def describe(values):
        return {"median": median(values), "min": min(values), "max": max(values)}
    assert len({e["device"] for e in entries}) == 1
    result = {"device": entries[0]["device"], "budgets": entries[0]["budgets"], "processes": len(entries)}
    assert all(e["budgets"] == result["budgets"] for e in entries)
    for side in (*SIDES, DELTA):
        result[side] = {
            metric: {
                p: describe([e[side][metric][p] for e in entries])
                for p in ("median", "p95", "p99")
            } for metric in KEYS
        }
    return result


def series(archive, prepared):
    meta = json.loads((archive / "manifest.json").read_bytes())
    assert meta["plans"] == inputs(prepared)
    folders = sorted(p for p in archive.glob("run*") if p.is_dir())
    assert len(folders) == meta["rounds"] >= 4
    assert folders == [archive / f"run{i+1:02d}" for i in range(len(folders))]
    result = {}
    # Initial archives tested the two six-vertex scenes before adding grids.
    groups = meta.get("groups", {**GROUPS, "visibility": ("dense", "sparse")})
    for group, cases in groups.items():
        assert group in GROUPS and cases and all(c in GROUPS[group] for c in cases)
        for case in cases:
            src = prepared / group / case
            log = [check_run(p / group / case, src) for p in folders]
            trial = result[case] = summarize(log)
            def q(side, key):
                return trial[side][key]["median"]["median"] * 1000
            print(case, *(f"{key[:-2]} us {q('reference', key):.2f}/{q('candidate', key):.2f}"
                          f" ({q(DELTA, key):+.2f})" for key in KEYS))
    assert len({v["device"] for v in result.values()}) == 1
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--archive", type=Path, required=True)
    parser.add_argument("--prepared", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--exe", type=Path, help="record into a new archive, otherwise verify it")
    parser.add_argument("--rounds", type=int, default=4)
    parser.add_argument("--group", choices=tuple(GROUPS), help="record just one group")
    args = parser.parse_args()
    if args.exe is not None:
        if args.rounds < 4:
            parser.error("at least four processes per case")
        groups = {args.group: GROUPS[args.group]} if args.group else GROUPS
        record(args.exe.resolve(), args.archive, args.prepared.resolve(), args.rounds, groups)
    data = series(args.archive, args.prepared)
    with args.out.open("x", encoding="utf8") as output:
        json.dump(data, output, indent=2)
        output.write("\n")
