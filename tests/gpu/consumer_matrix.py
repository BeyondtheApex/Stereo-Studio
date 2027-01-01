"""One control trace across actor count, CPU executor and independent writer pressure."""
import argparse
import csv
import json
from pathlib import Path
import re
import subprocess
import tempfile
import sys

from check_consumers import actors
from compare_deferred import check, digest, snapshot, take, TOTAL, STRIDE, WARMUP

sys.path.insert(0,str(Path(__file__).resolve().parents[2]))
from tools.performance.timeline import delivery, stats


def rows(path):
    with path.open(newline="", encoding="utf-8-sig") as file:
        return list(csv.DictReader(file))


def scene(program, count):
    plan = actors(program, count)
    plan["sequence"] = dict(version=1, markers=[dict(at=.055, name="early"), dict(at=.991, name="late")])
    return json.dumps(plan, sort_keys=True).encode()


def command(exe, program, folder, workers, slow):
    options = ["--parallel-frame", "--pipeline-simulation"] if workers else []
    if slow:
        options += ["--disk-mib-s", "1"]
    files = {"--metrics": "frames.csv", "--shot": "display.png", "--capture": "shots",
             "--actors": "actors.csv", "--views": "views.csv", "--input-log": "input.jsonl",
             "--events": "events.jsonl"}
    return [str(exe), "--program", str(program), "--headless", "--profile", "--validate",
            "--size", "320x180", "--shadow", "256", "--fps", "90", "--rate", "120",
            "--frames", str(TOTAL), "--photo-hz", "15", "--workers", str(workers),
            *options, *(v for flag, name in files.items() for v in (flag, str(folder/name)))]


def run(folder, argv):
    folder.mkdir()
    (folder/"command.json").write_text(json.dumps(argv), encoding="utf8")
    with (folder/"runtime.log").open("wb") as log:
        result = subprocess.run(argv, stdout=log, stderr=subprocess.STDOUT, timeout=75)
    if result.returncode:
        raise RuntimeError((folder/"runtime.log").read_bytes().decode("utf8", "replace")[-1600:])


def inspect(folder, count, workers, slow):
    log = (folder/"runtime.log").read_text(encoding="utf8", errors="replace")
    frames = rows(folder/"frames.csv")
    check(f" workers={workers} " in log and "Vulkan errors=0 warnings=0" in log and
          f"physics=direct frames={TOTAL}" in log and "physics steps=142 " in log and
          " errors=0 warnings=0 sdk_" in log, "Incorrect CPU, validation or solver")
    check(len(frames) == TOTAL and len(rows(folder/"actors.csv")) == count*TOTAL and
          len(rows(folder/"views.csv")) == TOTAL, "Missing per-actor or stereo samples")
    for i, row in enumerate(frames):
        check([int(row[k]) for k in ("frame","actors","tick","presented","valid")] ==
              [i,count,i*4//3,1,1] and int(row["rt_active"]) == 0 and
              0 < int(row["frame_start_ns"]) <= int(row["rt_draw_start_ns"]) <= int(row["rt_draw_end_ns"]),
              f"Broken version or foreground boundary {i}")
    check(len({r["version"] for r in frames}) == TOTAL and
          all(int(r["jobs_parallel"]) == bool(workers) for r in frames) and
          any(int(r["sim_record_workers"]) for r in frames) == bool(workers),
          "Executor, forecast or presentation identity missing")
    if count > 1:
        check(all(int(r["job_roles_parts"]) == (count-1 if workers else 1) for r in frames),
              "Actor batch partitioning changed")
    events = [json.loads(line) for line in (folder/"events.jsonl").read_bytes().splitlines()]
    check([(e["type"], e["tick"], e.get("name")) for e in events] ==
          [("ownership",0,None),("marker",6,"early"),("grab",100,None),("marker",118,"late")],
          "Missing, duplicated or misplaced edge")
    images, skipped = take(folder, "c" if slow else "b", frames, log)
    trace = rows(folder/"frames.csv.outputs.csv")
    timing = delivery(frames, trace)
    check(timing["requests"] == TOTAL//STRIDE and timing["status"].get("written") == len(images) and
          timing["status"].get("dropped",0) + timing["status"].get("gaps",0) == len(skipped),
          "Timeline and files disagree")
    if slow:
        check(timing["delayMs"]["write"]["p50"] > 200 and timing["peakUnacknowledged"] > 1,
              "Missing delayed writer on the trace")
    high = {k:int(re.search(r"\b"+k+r"=(\d+)",log)[1]) for k in
            ("peak_pending","peak_held_bytes","snapshot_peak_bytes","peak_bytes","max_lag_frames")}
    check(0 < high["peak_pending"] <= 3 and
          0 < high["snapshot_peak_bytes"] <= 3*320*180*8 and
          0 < high["peak_held_bytes"] <= 3*320*180*8, "Unbounded or absent occupancy")
    state = {name:digest(folder/name) for name in
             ("actors.csv","views.csv","input.jsonl","events.jsonl","display.png","display-right.png")}
    check(state["display.png"] != state["display-right.png"], "Identical eyes")
    perf = {k:stats(float(r[k]) for r in frames[WARMUP:]) for k in
            ("frame_ms","gpu_ms","wait_ms","submit_ms","animation_ms")}
    return dict(state=state, timing=timing, peaks=high, perf=perf, images=images,
                draws=sum(int(r["draws"]) for r in frames),
                upload=sum(int(r["render_upload_bytes"]) for r in frames),
                evidence={n:digest(folder/n) for n in ("runtime.log","frames.csv","frames.csv.outputs.csv")})


def exercise(opts, folder):
    if not opts.replay:
        folder.mkdir()
    author = opts.program.resolve(strict=True)
    exe = opts.player.resolve(strict=True)
    study = dict(inputs=snapshot(exe, author), runs={})
    for count in (1,4):
        program = folder/f"actors-{count}.ir.json"
        current = scene(author,count)
        if not opts.replay:
            program.write_bytes(current)
        check(program.read_bytes() == current, "Fixture has been changed")
        reference = None
        for workers in (0,4):
            for slow in (False,True):
                key = f"actors-{count}-workers-{workers}-{'slow' if slow else 'normal'}"
                out = folder/key
                argv = command(exe,program,out,workers,slow)
                if not opts.replay:
                    run(out,argv)
                check(json.loads((out/"command.json").read_bytes()) == argv,"Changed command line")
                result = inspect(out,count,workers,slow)
                if reference is None:
                    reference = result
                for field in ("state","draws","upload"):
                    check(result[field] == reference[field], f"Changed {field} at {key}")
                for frame, images in result["images"].items():
                    check(reference["images"][frame] == images, f"Changed image at {key} frame {frame}")
                study["runs"][key] = result
                print(key,result["timing"]["status"],result["peaks"],flush=True)
    check(study["inputs"] == snapshot(exe,author),"Runtime or source changed during test")
    file = folder/"results.json"
    encoded = json.dumps(study,indent=2)
    if opts.replay:
        check(json.loads(file.read_bytes()) == json.loads(encoded),"Different lifetime evidence")
    else:
        file.write_text(encoded,encoding="utf8")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--player",required=True,type=Path)
    cli.add_argument("--program",required=True,type=Path)
    cli.add_argument("--out",type=Path)
    cli.add_argument("--replay",action="store_true")
    p = cli.parse_args()
    if p.out:
        exercise(p,p.out.resolve())
    elif p.replay:
        cli.error("Supply the retained --out directory")
    else:
        with tempfile.TemporaryDirectory(prefix="studio-matrix-") as temp:
            exercise(p,Path(temp)/"study")
