"""Cold project checks, native replay and paired startup measurements."""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
from statistics import median
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path[:0] = [str(ROOT / p) for p in ("tools", "tools/performance", "tests/bundle", "tests/compute")]
from launcher.freeze import ENTRY, INVENTORY, freeze, verify
from host import HostCapture
from playback import require
from players import witness
from relocate import isolated_environment


def invoke(*command, cwd, code=0, reason=None, env=None, costs=None):
    start = time.perf_counter()
    with subprocess.Popen(command, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as proc:
        try:
            out = proc.communicate(timeout=90)[0].decode("utf8", errors="replace")
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.communicate()
            raise
        if costs is not None:
            costs["wall_ms"] = (time.perf_counter()-start)*1000
            costs["process"] = HostCapture(proc).result()
        require(proc.returncode == code and (not reason or re.search(reason, out, re.I)),
                f"{command} expected {code} {reason}, got {proc.returncode}\n{out}")
        if code or "--check" in command or "--prepare" in command:
            require("start extent=" not in out and "device=" not in out and "Vulkan errors=" not in out, out)
        return out


def record(out, key):
    line, = [s for s in out.splitlines() if s.startswith(key+" ")]
    return json.loads(line[len(key)+1:])


def startup(out, extent):
    data = record(out, "host_startup")
    stages = ("host", "admission", "platform", "device", "renderer", "world",
              "services", "until_frame", "frame_prepare", "frame_submit")
    parts = [data[k+"_ms"] for k in stages]
    program = data["program"]
    fields = [program[name + "_ms"] for name in ("read", "json", "typed")]
    require(program["bytes"] > 0 and all(math.isfinite(v) and v >= 0 for v in fields) and
            sum(fields) <= data["admission_ms"] + 1e-6, data)
    require(data["render_extent"] == list(extent) and data["api"] and data["adapter"] and
            data["multiview_limit"] >= 2 and all(0 <= v < math.inf for v in parts) and
            math.isclose(sum(parts), data["to_handoff_ms"], abs_tol=1e-6) and
            data["host_ms"] >= record(out,"launch_host")["verify_ms"] > 0, data)
    return data


class Fixture:
    def __init__(self, args, root):
        self.host, self.root = args.host.resolve(), root
        self.project = root/"项目 files"
        plugins = self.project/"plugins"
        plugins.mkdir(parents=True)
        for file in ("project.ts", "scene.ts"):
            shutil.copy2(HERE/file, self.project/file)
        for source, name in ((args.coordinates, "coordinates"), (args.observer, "observer")):
            shutil.copy2(source, plugins/(name+".dll"))
        self.seed = self.project/"base.ir.json"
        self.visual = args.provider == "NONE"
        source = HERE / ("inside-none.ts" if self.visual else "inside.ts")
        invoke(args.node, ROOT/"authoring/build.mjs", source, "--project-root", HERE,
               "--out", self.seed, cwd=root)
        self.command = [args.node, ROOT/"tools/launcher/launch.mjs", "--bin", self.host.parent,
                        "--asset", "scene="+str(self.seed)]
        self.normal = [*self.command, self.project/"project.ts", "--set", "--rate=120", "--unset", "--profile"]

    def start(self, folder, *extra, **kwargs):
        out = invoke(*self.normal, "--out", folder, *extra, cwd=self.root, **kwargs)
        if not kwargs.get("code"):
            require("displayHz=90 displayHz_source=project" in out and
                    "physicsHz=120 physicsHz_source=cli" in out and
                    "startSeconds=0.125 startSeconds_source=program" in out, out)
            data = json.loads((folder/"launch.json").read_bytes())
            require(data["options"]["--rate"] == {"project":"60", "cli":"120"} and
                    data["options"]["--profile"] == {"project":True, "cli":False} and
                    len(data["modules"]) == 2 and record(out, "launch_host")["native_abi"] > 0, out)
            require((folder/"program.ir.json").read_bytes() == self.seed.read_bytes(), "Changed authored IR")
        return out


def admission(f):
    # No staged bindings, generated program or execution of trusted project code
    # is needed for a plain SDK type check, including across Windows drives.
    command = (f.command[0], ROOT/"authoring/build.mjs", "--project-root", f.project, "--types-only")
    before = sorted(f.project.rglob("*"))
    check = invoke(*command, f.project/"project.ts", f.project/"scene.ts", cwd=f.root)
    require("strict checks passed" in check and sorted(f.project.rglob("*")) == before,
            "Type check changed the project")
    invoke(*command, cwd=f.root, code=1, reason="requires .ts entries")
    invoke(*command, HERE/"project.ts", cwd=f.root, code=1, reason="entry below")
    invalid = f.project/"invalid.ts"
    invalid.write_text("import type {Project} from 'studio/launcher'\n"
                       "export default {program:'base.ir.json',launch:{input:{commandReplay:1}}} satisfies Project\n",
                       encoding="utf8")
    invoke(*command, invalid, cwd=f.root, code=1, reason="TS2322")
    invalid.unlink()
    run = f.root/"accepted"
    log = f.start(run, "--prepare")
    require("launch_checked_ms=" in log and not (run/"frame.csv").exists(), log)
    original = (run/"launch.json").read_bytes()
    invoke(f.host, "--check", run/"launch.json", cwd=f.root)
    f.start(run, "--prepare", code=2, reason="already exists")
    f.start(f.root/"repeat", "--set", "--rate=90", code=2, reason="Repeated override")
    for i, (setting, reason) in enumerate((
            ("--preset=absent", "Unknown --preset"), ("--frames", "Missing value for --frames"),
            ("--headless=--program", "Unexpected value after --headless"),
            ("--loop", "--loop conflicts"), ("--metrics=launch.json", "input alias"))):
        dest = f.root/f"failure-{i}"
        extra = ["--set", "--no-loop"] if setting == "--loop" else []
        f.start(dest, "--prepare", "--set", setting, *extra, code=1, reason=reason)
        require(not dest.exists(), "Failed preflight published a run")
    bad = f.project/"bad.ts"
    for i, (source, reason) in enumerate((
            ("{program:42} satisfies import('studio/launcher').Project", "TS2322"),
            ("{program:'../base.ir.json'}", "project-relative"),
            ("{program:'base.ir.json',options:{'--program':'other'}}", "Expected a Project"),
            ("{program:'base.ir.json',modules:['plugins/coordinates.dll','plugins/alias.dll']}", "Duplicate input"),
            ("{program:'base.ir.json',launch:{tasks:{workers:33}}}", "launch/tasks/workers"),
            ("{program:'base.ir.json',launch:{device:{adapter:-1}}}", "launch/device/adapter"),
            ("{program:'base.ir.json',launch:{events:{sources:[{name:'clock',frames:[1,0]}]}}}", "Unordered launch"),
            ("{program:'base.ir.json',launch:{events:{sources:[{name:'camera'}]}}}", "single source"))):
        if i == 3:
            os.link(f.project/"plugins/coordinates.dll", f.project/"plugins/alias.dll")
        bad.write_text("export default "+source, encoding="utf8")
        invoke(*f.command, bad, "--out", f.root/f"bad-{i}", "--prepare", cwd=f.root, code=2, reason=reason)
    bad.write_text("export default {program:'base.ir.json',launch:{device:{headless:true}}}", encoding="utf8")
    direct = f.root/"direct"
    invoke(*f.command, bad, "--out", direct, "--prepare", cwd=f.root)
    require(not (direct/"program.ir.json").exists(), "Copied an existing IR")
    before = f.seed.read_bytes()
    f.seed.write_bytes(before+b" ")
    invoke(f.host, "--check", direct/"launch.json", cwd=f.root, code=1, reason="digest mismatch")
    f.seed.write_bytes(before)
    # A headless compute program is valid on its own. Scene extensions must
    # be rejected by the same native admission as ordinary playback.
    invoke(f.command[0], ROOT/"authoring/build.mjs", ROOT/"tests/compute/buffers.ts",
           "--out", f.project/"compute.ir.json", cwd=f.root)
    bad.write_text("export default {program:'compute.ir.json',launch:{device:{headless:true}}}", encoding="utf8")
    compute = f.root/"compute"
    invoke(*f.command, bad, "--out", compute, "--prepare", cwd=f.root)
    plan = json.loads((compute/"launch.json").read_bytes())
    plan["modules"] = json.loads(original)["modules"]
    blocked = compute/"world.json"
    blocked.write_text(json.dumps(plan), encoding="utf8")
    invoke(f.host, "--check", blocked, cwd=f.root, code=1, reason="Native world tasks require a scene")
    # The native boundary revalidates receipts independently of the authoring checks.
    candidate = run/"bad.json"
    request = json.loads(original)
    module = request["modules"][0]
    def reject(reason, **fields):
        candidate.write_text(json.dumps(request | fields), encoding="utf8")
        invoke(f.host, "--check", candidate, cwd=f.root, code=1, reason=reason)
    reject("contract mismatch", contracts="0"*64)
    reject("absolute project root", project="../other")
    reject("digest mismatch", modules=[module | {"sha256":"0"*64}])
    reject("project-relative", modules=[module | {"file":str(f.project/module["file"])}])
    reject("project-relative", modules=[module | {"file":"../other.dll"}])
    reject("Duplicate native module", modules=[module, module | {"file":"plugins/alias.dll"}])
    reject("reserved launch option", options={"--help":{"cli":True}})
    reject("Unknown source", options={"--frames":{"config":"1"}})
    reject("Unknown launch option", options={"--workerz":{"project":False}})
    reject("Missing project value", options={"--workers":{"project":False,"cli":"0"}})
    reject("Invalid argument --workers", options={"--workers":{"project":"33", "cli":"0"}})
    reject("Invalid argument --samples", options={"--samples":{"project":"3", "cli":"4"}})
    reject("Invalid dimensions", options={"--size":{"project":"20x80", "cli":"640x480"}})
    reject("Unrecognized value for --style", options={"--style":{"project":"invalid", "cli":"warm"}})
    reject("Pipeline events", events={"sources":[{"name":"photo","frames":[0]}]})
    wrong = f.project/"plugins/not-a-module.dll"
    shutil.copy2(f.host.parent/"SDL3.dll", wrong)
    reject("Missing studio_module", modules=[dict(file="plugins/"+wrong.name,
                                                  sha256=hashlib.sha256(wrong.read_bytes()).hexdigest())])
    candidate.write_bytes(b'{"modules":[],'+original[1:])
    invoke(f.host, "--check", candidate, cwd=f.root, code=1, reason="Duplicate launch property")
    candidate.write_bytes(original+b'\0{}')
    invoke(f.host, "--check", candidate, cwd=f.root, code=1, reason="zero byte")
    reject("nested too deeply", events={"sources":[{"name":"camera","frames":[[]]}]})
    reject("Invalid launch text", options={"--sample\n":{}})
    require((run/"launch.json").read_bytes() == original, "Failure modified an accepted request")
    print("Checked TS types, overrides, source attribution, DLL registration and independent replay refusal")


def relocate(f, live, env):
    options = dict(binary=f.host.parent, work=Path(os.environ["FRAME_WORK"]),
                   sdk=Path(os.environ["VULKAN_SDK"]))
    release = f.root/"stage"
    inventory = freeze(live/"launch.json", release, **options)
    moved = release.rename(f.root/"原生 移位")
    # No live project path, original prepared directory or previous package root.
    f.project.rename(f.root/"retired-plugins")
    saved = live.rename(f.root/"recorded-launch")
    cwd = f.root/"empty"
    cwd.mkdir()
    require(verify(moved) == inventory and (moved/"licenses/EnTT.txt").is_file() and
            (moved/"licenses/VMA.txt").is_file(), "Dependency notices were not frozen")
    receipt = moved/"launch.json"
    host = moved/ENTRY
    request = json.loads(receipt.read_bytes())
    require(request["project"] == "." and request["options"]["--rate"] == {"project":"60","cli":"120"} and
            str(f.project) not in receipt.read_text(encoding="utf8"), "Non-portable launch receipt")
    require(not any(p.suffix in (".ts", ".mjs") for p in moved.rglob("*")), "Source file leaked into release")

    def refuses():
        try:
            verify(moved)
        except (ValueError, OSError):
            return
        raise ValueError("Accepted an incomplete launch package")

    for name in ("licenses/EnTT.txt", "SDL3.dll", request["modules"][0]["file"], "spv/templates.json"):
        src = moved/name
        outside = src.rename(f.root/"withheld")
        refuses()
        if name == request["modules"][0]["file"]:
            invoke(host, "--check", receipt, cwd=cwd, env=env, code=1, reason="Launch host failed")
        outside.rename(src)
    plugin = moved/request["modules"][0]["file"]
    original = plugin.read_bytes()
    plugin.write_bytes(original+b"damage")
    refuses()
    invoke(host, "--check", receipt, cwd=cwd, env=env, code=1, reason="digest mismatch")
    plugin.write_bytes(original)
    require(verify(moved) == inventory and (moved/INVENTORY).is_file(), "Restore changed package")
    invoke(host, "--check", receipt, cwd=cwd, env=env)
    out = invoke(host, receipt, cwd=cwd, env=env)
    require(not list(cwd.iterdir()), "Launch output used process directory instead of receipt directory")
    print("Frozen launch", len(inventory["files"]), "files", inventory["native"]["solver"],
          "old roots absent, dependency and digest failures refused")
    return saved, moved, out


def replay(f):
    reference = f.root/"reference"
    reference.mkdir()
    env = dict(os.environ, STUDIO_TEST_INPUT=str(f.project/"plugins/coordinates.dll"),
               STUDIO_TEST_OBSERVER=str(f.project/"plugins/observer.dll"))
    direct = invoke(f.host.with_name("studio_native_host.exe"), "--program", f.seed,
                    "--headless", "--preset", "inherit", "--frames", "11", "--size", "768x432",
                    "--shadow", "256", "--fps", "90", "--rate", "120", "--validate", "--no-capture",
                    "--metrics", "frame.csv", "--views", "views.csv", "--actors", "actors.csv",
                    "--events", "events.jsonl", "--sequence", "eyes", cwd=reference, env=env)
    live = f.root/"launched"
    first = f.start(live)
    frozen = f.root/"replay"
    frozen.mkdir()
    for name in ("launch.json", "program.ir.json"):
        shutil.copy2(live/name, frozen/name)
    # Remove source and assets from the original paths. Keep only the two selected binaries.
    archive = f.project.rename(f.root/"archive")
    shutil.copytree(archive/"plugins", f.project/"plugins")
    env = isolated_environment()
    if "VK_ADD_LAYER_PATH" in os.environ:
        env["VK_ADD_LAYER_PATH"] = os.environ["VK_ADD_LAYER_PATH"]
    second = invoke(f.host, frozen/"launch.json", cwd=archive, env=env)
    live, moved, portable = relocate(f, live, env)
    for run in (first, second, portable):
        startup(run, (768,432))
    reports = []
    for folder, out in ((reference, direct), (live, first), (frozen, second), (moved, portable)):
        (folder/"output.log").write_text(out, encoding="utf8")
        if f.visual:
            require("physics=inactive" in out and "physics steps=0 " in out, out)
        origin = "cli" if folder == reference else "project"
        require("Vulkan errors=0 warnings=0" in out and "extent=768x432x2 shadow=256 rate=120" in out and
                "dropped_events=0" in out and f"displayHz=90 displayHz_source={origin}" in out, out)
        require(re.search(r"native systems=3 input=22 .*rejected=0 disabled=0 failed=0 ", out) and
                "fixture generation=" in out, out)
        reports.append(witness(folder, {"roles":1}, 11, "768x432"))
    require(reports[0] == reports[1] == reports[2] == reports[3], "Native replay changed pixels, clocks, poses, views or events")
    (f.root/"witness.json").write_text(json.dumps(reports[0],indent=2), encoding="utf8")
    print("Two DLLs, 3 systems, 11 frames, 22 stereo layers and full non-timing state match without Node")


class FirstFrames:
    """One identical native invocation per launch after one untimed prime."""
    def __init__(self, root, host):
        self.root, self.host = root, host
        self.rows = []
        self.binary = self.digest(host)
        self.request = self.digest(root/"prepared"/"launch.json")

    @staticmethod
    def digest(path):
        return hashlib.sha256(path.read_bytes()).hexdigest()

    def start(self):
        stage = self.root/f"run-{len(self.rows)-1}"
        stage.mkdir()
        for name in ("launch.json", "program.ir.json"):
            shutil.copyfile(self.root/"prepared"/name, stage/name)
        out = invoke(self.host, stage/"launch.json", cwd=self.root)
        (stage/"output.log").write_text(out, encoding="utf8")
        require("Vulkan errors=0 warnings=0" in out and "rendered=11 presented=11" in out, out[-600:])
        sample = witness(stage, {"roles":1}, 11, "768x432")
        if not self.rows:
            self.baseline = sample
        require(sample == self.baseline, "First-frame workload changed")
        self.rows.append(startup(out, (768,432)))

    def write(self):
        rows = self.rows
        medians = {k:median(r[k] for r in rows[1:]) for k in rows[0] if k.endswith("_ms")}
        require(self.binary == self.digest(self.host) and self.request == self.digest(self.root/"prepared"/"launch.json"),
                "Changed host or launch during measurement")
        result = dict(exclude_from_trends=True, witness=self.baseline, warmup=rows[0], runs=rows[1:],
                      medians=medians, host=self.binary, launch=self.request)
        (self.root/"startup.json").write_text(json.dumps(result, indent=2, allow_nan=False), encoding="utf8")
        print("Native first handoff", len(rows)-1, "rounds", {k:round(v,3) for k,v in medians.items()})


def first_frame(f, rounds):
    require(rounds > 0, "Use at least one measured start")
    f.start(f.root/"prepared", "--prepare")
    measurement = FirstFrames(f.root, f.host)
    for _ in range(rounds + 1):
        measurement.start()
    measurement.write()


def cost(f, rounds):
    require(rounds > 0 and rounds % 2 == 0, "Use paired orders")
    stable = f.root/"prepared"
    f.start(stable, "--prepare")
    rows = []
    for n in range(-1, rounds):
        for mode in (["ts", "native"] if n % 2 == 0 else ["native", "ts"]):
            row = {"round":n, "mode":mode}
            if mode == "native":
                out = invoke(f.host, "--check", stable/"launch.json", cwd=f.root, costs=row)
            else:
                out = f.start(f.root/f"stage-{n}", "--prepare", costs=row)
                row["authoring_ms"] = record(out, "launcher")["authoring_ms"]
            row["verify_ms"] = record(out, "launch_host")["verify_ms"]
            row["admit_ms"] = float(re.search(r"launch_checked_ms=([0-9.e+-]+)",out)[1])
            require(row["process"]["cycles"] > 0, row)
            rows.append(row)
    data = dict(exclude_from_trends=True, request=json.loads((stable/"launch.json").read_bytes()), runs=rows)
    (f.root/"startup.json").write_text(json.dumps(data,indent=2,allow_nan=False), encoding="utf8")
    for mode in ("ts", "native"):
        group = [r for r in rows if r["round"] >= 0 and r["mode"] == mode]
        print(mode, "rounds", len(group), "median",
              {k:round(median(r[k] for r in group),3) for k in group[0] if k.endswith("_ms")})


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--node", default="node")
    parser.add_argument("--provider", choices=("MODULE", "BUILTIN", "NONE"), default="MODULE")
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("--coordinates", type=Path, required=True)
    parser.add_argument("--observer", type=Path, required=True)
    parser.add_argument("--mode", choices=["admission","replay","cost","first"], default="admission")
    parser.add_argument("--rounds", type=int, default=6)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    def execute(folder):
        f = Fixture(args, folder)
        if args.mode == "admission":
            admission(f)
        elif args.mode == "first":
            first_frame(f, args.rounds)
        elif args.mode == "replay":
            replay(f)
        else:
            cost(f, args.rounds)
    if args.out:
        args.out.mkdir(parents=True)
        execute(args.out.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="studio-launch-") as path:
            execute(Path(path))
