"""Drive a renderer-only project through typed clock, trigger and budget requests."""
import argparse
import csv
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

from check import HERE, ROOT, invoke, require


def test(root, args):
    stage = root / "workspace"
    stage.mkdir()
    project = stage / "project.ts"
    shutil.copyfile(HERE / "signals.ts", project)
    invoke(args.node, ROOT / "authoring/build.mjs", "--renderer", HERE / "signal-graph.ts",
           "--shaders", ROOT / "tests/gpu/renderer/shaders.json", "--out", stage / "graph.ir.json", cwd=root)
    base = [args.node, ROOT / "tools/launcher/launch.mjs", project, "--bin", args.host.parent, "--prepare"]
    plans = []
    for name, extra, deferred in (("narrow", [], 4), ("wide", ["--set", "--budget-us=200"], 0)):
        run = root / name
        invoke(*base, "--out", run, *extra, cwd=root)
        manifest = run / "launch.json"
        data = json.loads(manifest.read_bytes())
        plans.append(data)
        expected = {"project": "100"} | ({"cli": "200"} if extra else {})
        require(data["options"]["--budget-us"] == expected, data)
        output = invoke(args.host, manifest, cwd=root)
        require("renderer frames=13 programs=3 submissions=11 " in output and
                f"event_signals=5 skipped_deadlines=0 rejected_requests=0 deferred={deferred}" in output and
                "Vulkan errors=0 warnings=0" in output, output)
        with (run / "signals.csv").open(encoding="utf8", newline="") as f:
            rows = list(csv.DictReader(f))
        require([int(r["frame"]) for r in rows] == list(range(13)), "Lost an idle pulse")
        submits = [int(r["submissions"]) for r in rows]
        half = [1, 1, 1, 1, 1, 0] if deferred else [1, 2, 2, 0, 0, 0]
        require(submits == [*half, *half, 1], submits)
        require(all(int(r["draws"]) == n and (float(r["gpu_ms"]) > 0) == (n > 0)
                    for r, n in zip(rows, submits)), "Unexpected work on an idle pulse")
        for unit in ("meter", "left", "right"):
            pixels = (run / "results" / f"{unit}.result.bin").read_bytes()
            require(pixels == bytes([255, 0, 0, 255])*35, "Unexpected renderer readback")

    bad = root / "invalid.json"
    plan = plans[0]
    inadequate = plan["options"] | {"--budget-us": {"project": "99"}}
    bad.write_text(json.dumps(plan | {"options": inadequate}))
    invoke(args.host, "--check", bad, cwd=root, code=1, reason="Insufficient --budget-us")
    missing = dict(plan)
    missing.pop("events")
    bad.write_text(json.dumps(missing))
    invoke(args.host, "--check", bad, cwd=root, code=1, reason="Unbound Renderer events")
    sources = plan["events"]["sources"]
    for reason, changes in (
        ("Unknown or duplicate", {"name": "absent"}), ("Unknown or duplicate", {"name": "meter"}),
        ("single source", {"frequencyHz": 30}), ("Unordered", {"frames": [2, 2]}),
        ("Unordered", {"frames": [8, 2]}), ("duration", {"frames": [13]}),
    ):
        bad.write_text(json.dumps(plan | {"events": {"sources": [sources[0], sources[1] | changes]}}))
        invoke(args.host, "--check", bad, cwd=root, code=1, reason=reason)
    for updated in ([sources[0], sources[1] | {"frames": []}], [sources[0] | {"frequencyHz": 0}, sources[1]]):
        bad.write_text(json.dumps(plan | {"events": {"sources": updated}}))
        invoke(args.host, "--check", bad, cwd=root, code=1)
    bad.write_text(json.dumps(plan | {"events": {"sources": sources[:1]}}))
    invoke(args.host, "--check", bad, cwd=root, code=1, reason="Missing Renderer event")
    # A fast producer publishes the latest sample once per pulse. Both
    # progressive units retain the earlier request on overlapping shutters.
    overlap = root / "overlap"
    overlap.mkdir()
    stream = {"sources": [sources[0] | {"frequencyHz": 180}, sources[1] | {"frames": [1, 2, 7, 8]}]}
    request = overlap / "launch.json"
    request.write_text(json.dumps(plan | {"events": stream}))
    output = invoke(args.host, request, cwd=root)
    require("renderer frames=13 programs=3 submissions=21 " in output and
            "event_signals=17 skipped_deadlines=12 rejected_requests=4 deferred=4" in output and
            "Vulkan errors=0 warnings=0" in output, output)
    for unit in ("meter", "left", "right"):
        require((overlap / "results" / f"{unit}.result.bin").read_bytes() == bytes([255, 0, 0, 255])*35,
                "Overlapping request changed a published export")
    # A shutter arriving on the last pulse cannot finish either exposure.
    # The completed meter must not be published as a misleading partial set.
    unfinished = root / "unfinished"
    unfinished.mkdir()
    changed = {"sources": [sources[0], sources[1] | {"frames": [12]}]}
    path = unfinished / "launch.json"
    path.write_text(json.dumps(plan | {"events": changed}))
    process = subprocess.run([args.host, path], cwd=root, capture_output=True, timeout=60)
    log = (process.stdout + process.stderr).decode("utf8", errors="replace")
    require(process.returncode == 1 and "No completed Renderer readback for" in log and
            not (unfinished / "results").exists(), log)
    print("PASS 39 pulses, 43 submissions, 9 exact images, 11 admission failures, 1 unfinished export")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--node", required=True)
    parser.add_argument("--host", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="studio-events-") as temp:
        test(Path(temp), args)
