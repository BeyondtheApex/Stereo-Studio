"""Reject one edit, then commit two valid replacements while the player renders."""
import argparse
import csv
import json
import math
import re
import statistics
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import workloads as w


def play(player, folder, workers, source, settings, spec, swap=False, foreground=False, broken_shader=False):
    folder.mkdir()
    ir = folder / "running.ir.json"
    metrics = folder / "metrics.csv"
    views = folder / "views.csv"
    raw = source.read_bytes()
    invalid, replacement, restore = raw + b"INVALID", raw + b" ", raw + b"\n\n"
    if swap:
        current = json.loads(raw)
        for relative, stage in w.shader_files(source, current, spec).items():
            target = folder / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(stage.read_bytes())
        roles = current["cast"]["roles"]
        w.require(len(roles) == 1, "expected one secondary performer")
        actor = roles[0]["name"]
        # Exercise failure during actor binding, or later when the completed
        # CPU candidate verifies the shader package.
        if broken_shader:
            valid = current["shading"]["module"]
            current["shading"]["module"] = "0" * 64
            invalid = json.dumps(current).encode("utf8")
            current["shading"]["module"] = valid
            rejection = "Program missing:"
        else:
            roles.append(roles[0])
            invalid = json.dumps(current).encode("utf8")
            roles.pop()
            rejection = "duplicate actor"
        w.require(roles[0]["skeleton"]["asset"] != current["skeleton"]["asset"], "expected two rigs")
        roles[0]["skeleton"]["asset"] = current["skeleton"]["asset"]
        replacement = json.dumps(current).encode("utf8")
    start = time.monotonic_ns()
    ir.write_bytes(raw)
    # The actor-only workload can run over 1600 fps in headless mode.
    frames = 3072 if swap else 1152
    command = [str(player), "--headless", "--validate", "--no-capture", "--watch",
               "--program", str(ir), "--frames", str(frames), "--fps", str(settings["fps"]),
               "--rate", str(settings["rate"]), "--size", "448x252", "--workers", str(workers),
               "--metrics", str(metrics), "--views", str(views)]
    if foreground:
        command.append("--foreground-assets")
    if swap:
        actors = folder / "actors.csv"
        command.extend(["--actors", str(actors)])
    if workers:
        command.append("--parallel-frame")

    saves = []

    def save(data):
        tmp = ir.with_suffix(".writing")
        tmp.write_bytes(data)
        tmp.replace(ir)
        saves.append((time.monotonic_ns() - start) / 1e6)

    reports = []
    with (folder / "console.log").open("w", encoding="utf8") as log, subprocess.Popen(
            command, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, encoding="utf8", errors="replace") as child:
        watchdog = threading.Timer(150, child.kill)
        watchdog.start()
        try:
            for line in child.stdout:
                log.write(line)
                if line.startswith("start extent="):
                    save(invalid)
                if line.startswith("Kept previous program."):
                    w.require(len(saves) == 1 and not reports, f"unexpected failure {line}")
                    w.require(not swap or rejection in line, f"unexpected rejection {line}")
                    if broken_shader:
                        w.require("0" * 64 in line and "manifest.json" in line,
                                  f"wrong package rejected {line}")
                    save(replacement)
                if line.startswith("reload="):
                    w.require(len(saves) == len(reports) + 2, "stale or duplicate load")
                    reports.append(dict(re.findall(r"(\w+)=([^ ]+)", line.strip())))
                    if len(reports) == 1:
                        save(restore)
            w.require(child.wait() == 0, "player failed")
        except BaseException:
            if child.poll() is None:
                child.kill()
            raise
        finally:
            watchdog.cancel()
    output = (folder / "console.log").read_text(encoding="utf8")
    w.require("Vulkan errors=0 warnings=0" in output, "validation")
    w.require(len(saves) == 3 and len(reports) == 2 and output.count("Program reloaded") == 2,
              "missing or duplicated reloads")
    worlds = [int(v) for v in re.findall(r"^entity_world=(\d+) ", output, flags=re.M)]
    w.require(len(worlds) == len(set(worlds)) == 3 and min(worlds) > 0, "missing or reused entity world")
    models = [dict(re.findall(r"(\w+)=([^ ]+)", line.strip())) for line in output.splitlines()
              if line.startswith("entity_world=") and "import_background=" in line]
    if models or foreground:
        w.require(len(models) == 3, "missing model preparation records")
        for index, row in enumerate(models):
            w.require(int(row["import_background"]) == int(index != 0 and not foreground),
                      "actor preparation ran on the wrong thread")
            w.require(math.isfinite(float(row["prepare_assets_ms"])) and float(row["prepare_assets_ms"]) >= 0,
                      "invalid preparation timing")
        expected = [(2, 0), (0, 1), (1, 1)] if swap else [(1, 0), (0, 1), (0, 1)]
        w.require([(int(r["imports"]), int(r["reused"])) for r in models] == expected,
                  "unexpected imported model lifetime")
    slots = [dict(re.findall(r"(\w+)=([^ ]+)", line.strip())) for line in output.splitlines()
             if line.startswith("asset_load_ms=") and "frame_allocations=" in line]
    if swap and slots:
        w.require(len(slots) == 3, "Rejected candidate changed frame storage")
        previous = 0
        for index, record in enumerate(slots):
            new, kept, peak = (int(record[k]) for k in ("frame_new_bytes", "frame_reused_bytes", "frame_peak_bytes"))
            w.require(peak == previous + new and 0 <= kept <= previous and new > 0,
                      "Invalid frame storage peak or stale model storage")
            w.require((int(record["frame_allocations"]), int(record["frame_reused"])) ==
                      ((6, 3) if index else (9, 0)), "Unexpected allocation during model replacement")
            previous = new + kept
        w.require(previous == int(slots[0]["frame_new_bytes"]), "Original frame capacity failed to return")
    cuts = []
    for index, report in enumerate(reports, 2):
        w.require(int(report["reload"]) == int(report["epoch"]) == index, "revision drift")
        w.require(int(report["decode_worker"]) == bool(workers), "foreground decoding")
        w.require(int(report["bytes"]) == len(replacement if index == 2 else restore), "stale source bytes")
        cuts.append(int(report["frame"]))
    with metrics.open(encoding="utf-8", newline="") as stream:
        rows = list(csv.DictReader(stream))
    with views.open(encoding="utf-8", newline="") as stream:
        cameras = list(csv.DictReader(stream))
    w.require(len(rows) == len(cameras) == frames, "missing display")
    rev = 1
    first = 0
    for i, (row, camera) in enumerate(zip(rows, cameras, strict=True)):
        if i in cuts:
            rev += 1
            first = i
        expected = math.floor((i - first) / settings["fps"] * settings["rate"] + 1e-8)
        w.require(int(row["frame"]) == int(camera["frame"]) == i and row["presented"] == "1",
                  f"missing frame {i}")
        w.require(int(row["tick"]) == int(camera["tick"]) == expected, f"wrong tick {i}")
        w.require(int(camera["epoch"]) == rev and
                  int(row["version"]) == int(camera["version"]) == (rev << 40 | i),
                  f"wrong epoch {i}")
    w.require(rev == 3 and 0 < cuts[0] < cuts[1] < frames - 1, "invalid cut order")
    if swap:
        with actors.open(encoding="utf-8", newline="") as stream:
            partner = [row for row in csv.DictReader(stream) if row["name"] == actor]
        w.require(len(partner) == frames, "lost or duplicated actor")
        for i, row in enumerate(partner):
            w.require(int(row["frame"]) == i and row["epoch"] == cameras[i]["epoch"], "wrong actor world")
        def markers(i):
            return tuple(float(partner[i][p + "_" + a]) for p in ("eyes", "left_palm", "right_palm") for a in "xyz")
        w.require(markers(0) == markers(cuts[1]), "original actor failed to return")
        w.require(math.dist(markers(0), markers(cuts[0])) > .01, "same-name actor retained its previous model")
        w.require(worlds[1] > worlds[0] + 1, "failed candidate was not isolated")
    summary = {"command": command, "exe": w.sha(player), "source": w.sha(source), "saves_ms": saves,
               "models": models, "cut_markers": [markers(i) for i in (0, *cuts)] if swap else [],
               "reports": reports, "worlds": worlds, "cut_frame_ms": [float(rows[i]["frame_ms"]) for i in cuts],
               "median_other_frame_ms": statistics.median(float(row["frame_ms"]) for i, row in enumerate(rows)
                                                         if i not in cuts)}
    (folder / "result.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print("workers", workers, "frames", len(rows), "cuts", cuts,
          "commit_ms", [r["commit_ms"] for r in reports], "PASS", flush=True)
    return summary


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("player", type=Path)
    p.add_argument("output", type=Path)
    p.add_argument("--inputs", type=Path, required=True)
    p.add_argument("--swap-model", action="store_true", help="exercise duplicate rejection and same-label mesh replacement")
    p.add_argument("--foreground-assets", action="store_true", help="move the same CPU preparation onto the frame owner")
    p.add_argument("--broken-shader", action="store_true", help="reject a complete CPU scene at shader validation")
    args = p.parse_args()
    if args.broken_shader and not args.swap_model:
        p.error("--broken-shader uses the actor workload, add --swap-model")
    source = args.inputs.resolve()
    folder = args.output.resolve()
    w.require(not folder.is_relative_to(source), "immutable inputs")
    manifest = w.validate(source)
    spec = manifest["cases"]["cast" if args.swap_model else "rigid"]
    if args.swap_model:
        for name in spec["assets"]:
            w.require(w.sha(source / name) == w.sha(args.player.resolve().parent / name), f"different asset {name}")
    folder.mkdir(parents=True)
    for workers in (0, 4):
        play(args.player.resolve(), folder / f"workers-{workers}", workers, source / spec["path"], manifest["settings"],
             spec, args.swap_model, args.foreground_assets, args.broken_shader)
    w.require(w.validate(source) == manifest, "changed inputs")


if __name__ == "__main__":
    main()
