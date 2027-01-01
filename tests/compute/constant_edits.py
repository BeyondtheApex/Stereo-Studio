"""Update only constant words on a live program with persistent buffer state."""
import argparse
import csv
import json
from pathlib import Path
import re
import shutil
import statistics
import subprocess
import tempfile
import threading
from playback import ROOT, SCENES, require, run, watch_frames


def exercise(player, node, output, legacy, paused, words=1, packed=False):
    path = output / "live.ir.json"
    require(1<=words<=4194304, "Invalid word count")
    if packed:
        size = output / "words.txt"
        size.write_text(str(words), encoding="ascii")
        run(node, ROOT/"authoring/build.mjs", SCENES/"packed_geometry.ts", "--out", path,
            "--asset", "words="+str(size))
    else:
        run(node, ROOT/"authoring/build.mjs", SCENES/"geometry.ts", "--out", path)
    doc = json.loads(path.read_bytes())
    if packed:
        seed = doc["compute"]["buffers"][0]
        require("words" not in seed and seed["blob"]["wordCount"]==words, "Expected a binary initializer")
        raw = output / ".studio/compute" / (seed["blob"]["sha256"]+".bin")
        require(raw.read_bytes()==bytes(4*words), "Unexpected counter contents")
    elif words>1:
        # Only the first counter is live. The remainder must stay unchanged
        # across a scalar-only edit. The GPU sees the same 4-byte view.
        source = doc["compute"]["buffers"][0]
        require(source["name"]=="tick" and source["words"]==[0], "Expected static seed")
        source.update(words=[0]*words, capacity=words)
    word = doc["compute"]["steps"][0]["params"]
    word[0] = 1
    path.write_text(json.dumps(doc), encoding="utf8")
    # A paused offscreen world can run thousands of frames per second.
    frames = (16384 if words>1 else 8192) if paused else 1536
    values = (2, 4, 3, 7, 1, 6, 8, 9)
    if not paused:
        frames = watch_frames(frames, len(values))
    table = output / "frames.csv"
    base = [str(player), "--program", str(path), "--headless", "--no-capture",
            "--workers", "4", "--parallel-frame", "--size", "448x252", "--shadow", "256",
            "--fps", "90", "--rate", "120"]
    if paused:
        base.append("--paused")
    command = [*base, "--watch", "--frames", str(frames), "--metrics", str(table),
               "--shot", str(output/"active.png")]
    if not paused:
        command.append("--validate")
    reports = []
    def publish(value):
        tmp = path.with_suffix(".new")
        word[0] = value
        tmp.write_text(json.dumps(doc), encoding="utf8")
        tmp.replace(path)
    with (output/"watch.log").open("w", encoding="utf8") as log, subprocess.Popen(
            command, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, encoding="utf8", errors="replace") as child:
        watchdog = threading.Timer(150, child.kill)
        watchdog.start()
        try:
            for line in child.stdout:
                log.write(line)
                if line.startswith("start extent="):
                    publish(values[0])
                if line.startswith("Kept previous program."):
                    raise AssertionError(line)
                if line.startswith("reload="):
                    reports.append(dict(re.findall(r"(\w+)=([^ ]+)", line.strip())))
                    if len(reports)<len(values):
                        publish(values[len(reports)])
            require(child.wait()==0, "Player failed")
        except BaseException:
            if child.poll() is None:
                child.kill()
            raise
        finally:
            watchdog.cancel()
    trace = (output/"watch.log").read_text(encoding="utf8")
    require(len(reports)==len(values) and "Vulkan errors=0 warnings=0" in trace, "Missing published edits")
    cuts = [int(r["frame"]) for r in reports]
    for i, report in enumerate(reports, 1):
        require(int(report["reload"])==i and int(report["epoch"])==(i+1 if legacy else 1), report)
        if not legacy:
            require(report.get("constants")=="1", "Not a constant-only replacement")
    with table.open(encoding="utf-8-sig", newline="") as f:
        rows = list(csv.DictReader(f))
    require(len(rows)==frames, "Lost frames")
    revision, first = 1, 0
    for i, row in enumerate(rows):
        if legacy and i in cuts:
            revision += 1
            first = i
        require(int(row["version"])==((revision<<40)|i) and row["presented"]=="1", row)
        if not paused:
            require(int(row["tick"])==(i-first)*120//90, f"Clock jump at {i}")
    # A clean start must see exactly the same final constants in both eyes.
    def final(label):
        run(*base, "--frames", 1 if paused else frames-first, "--shot", output/(label+".png"))
        return [(output/(label+eye+".png")).read_bytes() for eye in ("", "-right")]
    actual = [(output/("active"+eye+".png")).read_bytes() for eye in ("", "-right")]
    require(actual == final("fresh"), "Final parameters or timeline diverged")
    publish(1)
    require(all(x!=y for x, y in zip(actual, final("start"))), "Parameter edits had no visible effect")
    change = [float(r["commit_ms"]) for r in reports]
    summary = dict(legacy=legacy, paused=paused, words=words, packed=packed, changes=change, median_ms=statistics.median(change),
                   maximum_ms=max(change), cuts=cuts, frames=frames,
                   edit_frames=[float(rows[n]["frame_ms"]) for n in cuts],
                   timings={k:[float(r[k]) for r in reports] for k in
                            ("read_ms","queue_ms","decode_ms","stage_ms","dispatch_ms","commit_ms")})
    (output/"summary.json").write_text(json.dumps(summary, indent=2)+"\n", encoding="utf8")
    print(summary)


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--player", type=Path, required=True)
    p.add_argument("--node", default=shutil.which("node"))
    p.add_argument("--output", type=Path)
    p.add_argument("--legacy", action="store_true", help="Run the frozen full-rebuild player")
    seeds = p.add_mutually_exclusive_group()
    seeds.add_argument("--inline-words", type=int, default=1, help="Persistent seed size in uint32 words")
    seeds.add_argument("--file-words", type=int, help="Generate a file-backed persistent seed")
    p.add_argument("--paused", action="store_true", help="Timing run with fixed input and no validation layer")
    args = p.parse_args()
    seed = (args.inline_words, False) if args.file_words is None else (args.file_words, True)
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
        exercise(args.player.resolve(), args.node, args.output.resolve(), args.legacy, args.paused, *seed)
    else:
        with tempfile.TemporaryDirectory(prefix="constants-") as folder:
            exercise(args.player.resolve(), args.node, Path(folder), args.legacy, args.paused, *seed)
