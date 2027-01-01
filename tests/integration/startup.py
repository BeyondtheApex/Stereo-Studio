"""Validate typed launch clocks against direct CLI references and the actual fixed tick."""
import argparse
import copy
import hashlib
import json
import math
from pathlib import Path
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/entities"))
from asset_reload import watch
from behavior_playback import call, require, table, write


def playback(player, program, folder, args, frequency, rate, start):
    count = 9
    folder.mkdir()
    actors, views, events = (folder / f for f in ("actors.csv", "views.csv", "events.jsonl"))
    log = call(player, "--program", program, "--headless", "--validate", "--no-capture", "--workers", 0,
               "--size", "256x144", "--shadow", 256, "--frames", count, "--sequence", folder / "eyes",
               "--actors", actors, "--views", views, "--events", events, *args)
    (folder / "playback.log").write_text(log, encoding="utf8")
    require("Vulkan errors=0 warnings=0" in log and "dropped_events=0" in log, log)
    rows = table(actors)
    require(len(rows) == count, "Missing actor samples")
    for i, row in enumerate(rows):
        when = start + i / frequency
        require(int(row["tick"]) == math.floor((when+1e-9)*rate), f"Wrong step at {when} s")
        require(abs(float(row["time_s"])-when) < 1e-6, f"Wrong sample at frame {i}")
    eyes = {f.name: hashlib.sha256(f.read_bytes()).hexdigest() for f in (folder / "eyes").glob("*.png")}
    require(len(eyes) == 2*count, "Expected both eyes on every frame")
    return (actors.read_bytes(), views.read_bytes(), events.read_bytes(), eyes), log


def reload(player, program, folder):
    folder.mkdir()
    source = write(folder / "play.ir.json", program)
    changed = copy.deepcopy(program)
    changed["runtime"]["base"]["clock"]["physicsHz"] = 240
    switched = copy.deepcopy(program)
    switched["runtime"]["presets"][1]["settings"]["simulation"] = "realtime"
    valid = dict(program, history=0)
    actors = folder / "actors.csv"
    frames = 2048
    cmd = [str(player), "--program", str(source), "--headless", "--validate", "--watch", "--paused",
           "--size", "256x144", "--shadow", "256", "--workers", "2", "--no-capture", "--frames", str(frames),
           "--preset", "dynamic", "--actors", str(actors)]
    _, reports = watch(cmd, folder, [(source, json.dumps(changed).encode(), "Changing a startup plan"),
                                     (source, json.dumps(switched).encode(), "Changing a startup plan"),
                                     (source, json.dumps(valid).encode(), None)], preserve_metadata=False)
    require(len(reports) == 1, "Incompatible startup replaced the running world")
    cut = int(reports[0]["frame"])
    rows = table(actors)
    require(len(rows) == frames and 0 < cut < frames, "Missing replacement samples")
    for i, row in enumerate(rows):
        require(int(row["epoch"]) == (1 if i < cut else 2) and int(row["tick"]) == 0,
                f"Unexpected activation at frame {i}")


def check(player, node, out, visual=False):
    scene = ROOT / "authoring/studio.ir.json"
    authored = out / "startup.ir.json"
    if visual:
        scene = out / "visual.ir.json"
        call(node, "authoring/build.mjs", "--out", scene, "tests/runtime/Visual.ts")
    source = "VisualStartup.ts" if visual else "startup.ts"
    call(node, "authoring/build.mjs", "--out", authored, "tests/runtime/"+source)
    doc = json.loads(authored.read_bytes())
    plain = {k: v for k, v in doc.items() if k not in ("runtime", "contract")}
    require(plain == json.loads(scene.read_bytes()), "Startup changed the scene workload")
    first = out / "saved.ir.json"
    cases = [
        ("fixed", ["--save-program", first], 30, 60, .125, "physicsHz_source=preset"),
        ("dynamic", ["--preset", "dynamic"], 144, 120, 0, "physicsHz_source=program"),
        ("standard", ["--preset", "standard"], 90, 120, 0, "startSeconds_source=preset"),
        ("inherit", ["--preset", "inherit"], 90, 120, .125, "displayHz_source=program"),
        ("override", ["--fps", 60, "--rate", 240, "--time", 0], 60, 240, 0, "startSeconds_source=cli"),
    ]
    for label, flags, hz, rate, start, origin in cases:
        expected, _ = playback(player, scene, out/(label+"-cli"), ["--fps", hz, "--rate", rate, "--time", start],
                               hz, rate, start)
        actual, log = playback(player, first if label == "dynamic" else authored, out/label, flags, hz, rate, start)
        require(actual == expected, f"Preset diverged from equivalent CLI input {label}")
        if visual:
            require("physics=inactive" in log and "physics steps=0 " in log, log)
        require(origin in log and log.index(origin) < log.index("device="), f"Late clock selection {label}")
        mode = {"fixed": "fixed", "override": "fixed"}.get(label, "auto")
        source = "default" if label in ("standard", "inherit") else "preset"
        mode_line = f"simulation={mode} simulation_source={source}"
        require(mode_line in log and log.index(mode_line) < log.index("device="), f"Wrong simulation source {label}")
    require(json.loads(first.read_bytes()) == doc, "Saved IR lost its presets")
    # A fixed mode permits the legacy overlapping deterministic pipeline.
    flags = ["--pipeline-simulation"]
    expected, _ = playback(player, scene, out/"pipeline-cli", [*flags, "--fps", 30, "--rate", 60, "--time", .125],
                           30, 60, .125)
    actual, log = playback(player, authored, out/"pipeline", flags, 30, 60, .125)
    require(actual == expected and "simulation=fixed" in log, "Fixed pipeline no longer matches old playback")
    # These requests conflict before device construction, even on a headless host.
    for option in ("--exact", "--pipeline-simulation"):
        log = call(player, "--headless", "--program", authored, "--device", 255, "--preset", "live", option,
                   error="Realtime simulation conflicts")
        require(option in log and "device=" not in log, "Conflicting mode reached device construction")
    bad_default = copy.deepcopy(doc)
    bad_default["runtime"]["defaultPreset"] = "missing"
    repeated = copy.deepcopy(doc)
    repeated["runtime"]["presets"][1]["name"] = "fixed"
    bounds = copy.deepcopy(doc)
    bounds["runtime"]["presets"][1]["settings"]["clock"]["physicsHz"] = 500
    unknown = copy.deepcopy(doc)
    selected = next(p for p in unknown["runtime"]["presets"] if p["name"] == unknown["runtime"]["defaultPreset"])
    selected["settings"]["simulation"] = "unknown"
    inactive = copy.deepcopy(doc)
    inactive["runtime"]["presets"][1]["settings"]["simulation"] = "unknown"
    invalid = [(dict(doc, contract={"major": 1, "minor": 0}), "startup"),
               (unknown, "simulation"), (inactive, "simulation"),
               (bad_default, "runtime.defaultPreset"), (repeated, "duplicat"), (bounds, "physicsHz")]
    for i, (bad, text) in enumerate(invalid):
        source = write(out/f"bad-{i}.ir.json", bad)
        call(node, "authoring/build.mjs", "--verify", source, error=text)
        log = call(player, "--headless", "--program", source, "--device", 255, error=text)
        require("device=" not in log, "Invalid preset reached device construction")
    for program, args, error in [(scene, ["--preset", "fixed"], "Unknown --preset"),
                                 (authored, ["--preset", "missing"], "Unknown --preset"),
                                 (authored, ["--preset", "fixed", "--preset", "dynamic"], "Only one"),
                                 (authored, ["--rate", 29], "Invalid argument")]:
        call(player, "--headless", "--program", program, "--device", 255, *args, error=error)
    reload(player, doc, out / "watch")
    print("Matched five launch profiles and fixed pipeline playback, rejected invalid modes, verified rollback")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--player", type=Path, required=True)
    parser.add_argument("--node", default="node")
    parser.add_argument("--provider", choices=("MODULE", "BUILTIN", "NONE"), default="MODULE")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="studio-startup-") as tmp:
        check(args.player.resolve(), args.node, Path(tmp), args.provider == "NONE")
