"""Replay the initial memory footprint with the same complete scene and no edits."""
import argparse
import csv
from pathlib import Path
import subprocess

FRAMES = 96
FILES = ("playback.log", "frames.csv", "active.png", "active-right.png")


def counters(host, log, frames=None):
    # The process peak can precede the measured frame interval.
    line, = [row for row in log.splitlines() if row.startswith("host_interval ")]
    interval = dict(item.split("=") for item in line.split()[1:])
    if frames is not None and (interval["available"] != "1" or interval["scope_version"] != "2" or
                               interval["first"] != "0" or int(interval["frames"]) != frames):
        raise ValueError("Incomplete startup memory interval")
    initial, final = (int(interval[key+"_private_bytes"]) for key in ("initial", "final"))
    start, end = (int(interval[key+"_resident_bytes"]) for key in ("initial", "final"))
    return dict(initialPrivate=initial, finalPrivate=final, initialResident=start, finalResident=end,
                peakCommit=host["peak_commit_bytes"], peakResident=host["peak_working_set_bytes"],
                privateChange=final-initial, residentChange=end-start)


def summarize(root, doc, proof):
    import scene_stream as replay
    from stream_scale import check_start, w, write
    case = doc["case"]
    work = proof["work"][case]
    report = {}
    for (turn, role), run in zip(schedule(replay), doc["runs"], strict=True):
        w.require((turn, role) == (run["turn"], run["role"]), "Wrong memory sampling order")
        side = "base" if role == "repeat" else role
        folder = root / f"{turn:02}-{role}"
        w.require({key:w.sha(folder / key) for key in FILES} == run["files"], "Changed raw evidence")
        log = (folder / "playback.log").read_text(encoding="utf8")
        w.require(work["device"]+" validation=0" in log and "start extent=1920x1080x2 shadow=1024 rate=120" in log
                  and "physics=inactive" in log and "raster_samples=4 depth_resolve=min" in log, "Changed startup")
        asset, = [row for row in log.splitlines() if row.startswith("asset_load_ms=")]
        startup = dict(item.split("=") for item in asset.split())
        check_start(work, startup, role)
        w.require(all(startup[k] == value for k,value in work["cold"].items() if k!="buffer_submits"),
                  "Changed cold geometry, textures or staging")
        with (folder / "frames.csv").open(encoding="utf-8-sig", newline="") as src:
            rows = list(csv.DictReader(src))
        w.require(len(rows)==FRAMES and all(int(row["frame"])==i and int(row["version"])==(1<<40|i)
                  and int(row["tick"])==0 and row["presented"]=="1" for i,row in enumerate(rows)),
                  "An edit, missing frame or changed paused world")
        w.require([w.sha(folder / key) for key in ("active.png","active-right.png")] == work["eyes"] and
                  run["program"] == work["programs"][side], "Different program or eyes")
        sample = counters(run["host"], log, FRAMES)
        w.require(all(v > 0 for k,v in sample.items() if not k.endswith("Change")), "Missing memory counters")
        report.setdefault(role, []).append(sample)
    write(root / "memory.json", dict(measurements=w.sha(root / "runs.json"), unit="bytes", runs=report))
    for side, group in report.items():
        print(side, [round(row["peakCommit"]/2**20,2) for row in group], flush=True)


def schedule(replay):
    return [(i, role) for i,order in enumerate(replay.scale.ORDERS) for role in order]


def main():
    import scene_stream as replay
    from stream_scale import HostCapture, runtime, w, write
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--verified", type=Path, required=True)
    p.add_argument("--case", choices=("cast", "cast-16"), default="cast-16")
    p.add_argument("--summarize", action="store_true")
    args = p.parse_args()
    proof_root = args.verified.resolve(strict=True)
    out = args.out.resolve()
    source = proof_root / "verification.json"
    proof = w.read(source)
    players = replay.validate(proof_root, proof)
    origins = dict(verification=w.sha(source), case=args.case, frames=FRAMES, exclude_from_trends=True)
    if args.summarize:
        doc = w.read(out / "runs.json")
        w.require(all(doc[k] == v for k,v in origins.items()), "Different proof or case")
        w.require(w.read(out / "memory.json")["measurements"] == w.sha(out / "runs.json"),
                  "Changed process counters")
    else:
        out.mkdir(parents=True)
        doc = dict(origins, runs=[])
        for turn, role in schedule(replay):
            side = "base" if role == "repeat" else role
            exe = players[side][0]
            program = proof_root / f"{args.case}-00-{side}" / "program.ir.json"
            folder = out / f"{turn:02}-{role}"
            folder.mkdir()
            command = [exe, "--program", program, "--watch", "--headless", "--paused", "--no-capture",
                       "--parallel-frame", "--frames", str(FRAMES), "--size", "1920x1080", "--shadow", "1024",
                       "--fps", "90", "--rate", "120", "--workers", "4", "--metrics", folder/"frames.csv",
                       "--shot", folder/"active.png"]
            with (folder/"playback.log").open("w", encoding="utf8") as log, subprocess.Popen(
                    command, cwd=folder, env=runtime("time"), stdout=log, stderr=subprocess.STDOUT) as proc:
                host = HostCapture(proc)
                try:
                    w.require(proc.wait(timeout=90)==0, "Startup failed")
                except subprocess.TimeoutExpired:
                    proc.kill()
                    raise
                cost = host.result()
            files = {key:w.sha(folder / key) for key in FILES}
            doc["runs"].append(dict(turn=turn, role=role, host=cost, program=w.sha(program), files=files))
            write(out / "runs.json", doc)
        w.require(w.sha(source) == origins["verification"], "Proof changed")
        replay.validate(proof_root, proof)
    summarize(out, doc, proof)


if __name__=="__main__":
    main()
