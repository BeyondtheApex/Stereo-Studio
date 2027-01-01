"""Verify the same live actor graph in studio, the structured host and mock XR."""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
from reload import live
from textures import streamed

here = Path(__file__).resolve().parent
engine = here.parents[2]
sys.path.insert(0, str(engine / "tests/xr"))
from mock_run import test_environment


def run(*args, cwd, env=None, reject=None):
    p = subprocess.run(args, cwd=cwd, env=env, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, text=True, errors="replace", timeout=90)
    if reject:
        if not p.returncode or reject not in p.stdout or "device=" in p.stdout:
            raise AssertionError((reject, args, p.stdout))
        return
    if p.returncode:
        raise AssertionError((args, p.stdout))
    return p.stdout


def words(*values):
    return list(struct.unpack(f"<{len(values)}I", struct.pack(f"<{len(values)}f", *values)))


def digest(data):
    return hashlib.sha256(data).hexdigest()


def snapshot(folder):
    return {p.name: digest(p.read_bytes()) for p in sorted(folder.glob("*.bin"))}


def save(path, data):
    path.write_text(json.dumps(data, indent=2)+"\n", encoding="utf8")
    return path


def checked(log, metrics, frames, programs, draws, readback):
    assert "Vulkan errors=0 warnings=0" in log and "physics steps=" not in log, log
    assert f"renderer frames={frames} programs={programs} submissions={frames*programs}" in log, log
    rows = list(csv.DictReader(metrics.read_text(encoding="utf8").splitlines()))
    assert [int(x["frame"]) for x in rows] == list(range(frames))
    for i, row in enumerate(rows):
        assert int(row["draws"]) == draws and int(row["dispatches"]) == 2, row
        assert int(row["submissions"]) == programs and int(row["readback_bytes"]) == readback, row
        assert float(row["gpu_ms"]) > 0 and (not i or int(row["pipeline_builds"]) == 0), row


def build(args, project):
    build = [args.node, engine/"authoring/build.mjs"]
    for name, mode in (("Mixed", "renderer"), ("Production", "renderer"), ("World", "runtime")):
        shaders = here/("production.json" if name == "Production" else "shaders.json")
        extra = ["--shaders", shaders] if mode == "renderer" else []
        run(*build, "--"+mode, here/(name+".ts"), *extra, "--out", project/(name+".ir.json"), cwd=project)
    for extra in ([], ["--check"]):
        run(*build, "--bindings", here/"Bindings.ts", "--out", project/"host.bindings.json", *extra, cwd=project)
    run(*build, "--bindings", here/"ProductionBindings.ts", "--out", project/"production.bindings.json", cwd=project)
    for file in ("studio.glb", "studio.face.json"):
        shutil.copyfile(engine/"assets/characters"/file, project/file)
    shutil.copyfile(here/"Project.ts", project/"project.ts")
    return json.loads((project/"host.bindings.json").read_bytes())


def cold(args, root, project, spec, recorded, report):
    base = [args.player, "--headless", "--frames", "1", "--program", project/"Mixed.ir.json", "--bindings"]
    path = project/"invalid.bindings.json"
    table = recorded["tables"][0]
    cases = [
        (dict(spec, tables=[dict(table, unit="oops")]), "Unknown Renderer binding unit"),
        (dict(spec, tables=[dict(table, port="typo")]), "typo"),
        (dict(recorded, tables=[dict(table, stride=6)]), "aligned whole records"),
        (dict(recorded, tables=[dict(table, samples=[dict(t=.1, words=[1])])]), "initial table sample"),
        (dict(recorded, tables=[dict(table, samples=[dict(t=0, words=[1])])]), "table sample size"),
        (dict(recorded, tables=[table, table]), "duplicate Renderer input"),
        (dict(recorded, tables=[table]), "Missing Renderer input actors/tint"),
        (dict(spec, runtime=dict(spec["runtime"], edits=[spec["runtime"]["edits"][0]]*2)), "duplicate Runtime row"),
        (dict(spec, runtime=dict(spec["runtime"], edits=[dict(spec["runtime"]["edits"][0], words=[0])])),
         "Wrong edited row size"),
        (dict(spec, runtime=dict(spec["runtime"], edits=[dict(tick=1, column="tint", space="cast", owner="left")])),
         "Removing a missing row"),
        (dict(spec, casts=[dict(spec["casts"][0], actors=[dict(instanceOf=0, skeleton={})])]), "earlier Renderer actor"),
        (dict(spec, headset=[dict(unit="actors", port="tint", order=[1])]), "requires XR"),
        (dict(spec, physics=dict(spec["physics"], port="tint")), "Wrong solver pose port"),
        (dict(spec, unexpected=True), "unexpected"),
    ]
    for doc, error in cases:
        run(*base, save(path, doc), cwd=root, reject=error)
    path.write_text('{"format":"studio-renderer-bindings","version":1,"version":1}', encoding="utf8")
    run(*base, path, cwd=root, reject="Duplicate program property")
    bindings = project/"host.bindings.json"
    run(*base, bindings, "--bindings", bindings, cwd=root, reject="Repeated --bindings")
    shutil.copyfile(project/"studio.glb", project/"absent.glb")
    cast = spec["casts"][0]
    source = dict(cast, actors=[dict(skeleton=dict(asset="absent.glb")), cast["actors"][1]])
    run(*base, save(path, dict(spec, casts=[source])), cwd=root, reject="cast.shapeWeights")
    # Use disposable copies. Cover a hard link to a binary dependency as well
    # as its filename, the expression sidecar and the independent RuntimeIR.
    protected = [project/name for name in ("studio.glb", "studio.face.json", "World.ir.json", "host.bindings.json")]
    before = {f.name: digest(f.read_bytes()) for f in protected}
    for f in protected:
        run(*base, bindings, "--metrics", f, cwd=root,
            reject="Diagnostic paths" if f == bindings else "aliases a bound input")
    alias = root/"alias"
    alias.mkdir()
    (alias/"color.bin").hardlink_to(protected[0])
    run(*base, bindings, "--readback", alias, cwd=root, reject="aliases a bound input")
    after = {f.name: digest(f.read_bytes()) for f in protected}
    assert before == after
    report["cold"] = {"rejected": len(cases)+3+len(protected)+1, "before": before, "after": after}


def mixed(args, root, project, spec, recorded, pose, report):
    # The structured launcher checks the typed bindings before installing the
    # exact same project from a different current working directory.
    installed = root/"installed"
    run(args.node, engine/"tools/launcher/launch.mjs", project/"project.ts", "--prepare",
        "--bin", args.host.parent, "--out", installed, cwd=root)
    receipt = installed/"launch.json"
    request = json.loads(receipt.read_bytes())
    assert request["options"]["--bindings"] == {"project": "host.bindings.json"}
    log = run(args.host, receipt, cwd=root)
    checked(log, installed/"frames.csv", 4, 1, 9, 32071552)
    outputs = snapshot(installed/"results")
    assert set(outputs) == {x+".bin" for x in ("color", "depth", "id", "instances", "normal", "shadow", "vertices")}
    inputs = dict(recorded=recorded, ecs=dict(recorded, tables=[pose], runtime=spec["runtime"]))
    for name, doc in inputs.items():
        dst = root/name
        log = run(args.player, "--headless", "--validate", "--profile", "--frames", "4", "--time", ".0125",
                  "--fps", "90", "--metrics", root/(name+".csv"), "--readback", dst,
                  "--program", project/"Mixed.ir.json",
                  "--bindings", save(project/(name+".bindings.json"), doc), cwd=root)
        checked(log, root/(name+".csv"), 4, 1, 9, 32071552)
        assert snapshot(dst) == outputs, name
    # A repeated seek must sample the same animation and the last row edit.
    last = root/"last"
    log = run(args.player, "--headless", "--validate", "--profile", "--frames", "1", "--time", str(.0125+3/90),
              "--fps", "90", "--metrics", root/"seek.csv", "--readback", last,
              "--program", project/"Mixed.ir.json", "--bindings", project/"ecs.bindings.json", cwd=root)
    checked(log, root/"seek.csv", 1, 1, 9, 32071552)
    assert snapshot(last) == outputs
    instances = (last/"instances.bin").read_bytes()
    assert struct.unpack_from("<4I", instances, 256+96) == tuple(words(.2, .1, 1, 1))
    report["same_plan"] = {"program": digest((project/"Mixed.ir.json").read_bytes()),
                           "outputs": outputs, "sources": ["solver", "recorded", "ecs", "seek"]}


def stereo(args, root, project, report):
    scene = json.loads((project/"production.bindings.json").read_bytes())

    def render(doc, name, frames):
        out = root/name
        out.mkdir()
        env = test_environment(args.manifest, out, no_haptics=True)
        env["STUDIO_TEST_XR_UNORM"] = "1"
        env["STUDIO_TEST_XR_RELEASED"] = str(out/"released.rgba")
        log = run(args.surface, "--program", project/"Production.ir.json",
                  "--bindings", save(project/(name+".bindings.json"), doc), "--time", ".075",
                  "--fps", "90", "--frames", str(frames), "--window", "320x180", "--no-vsync", "--xr",
                  "--validate", "--profile", "--readback", out, "--metrics", out/"metrics.csv", cwd=out, env=env)
        checked(log, out/"metrics.csv", frames, 3, 8, 2073984)
        screen, = [json.loads(line.split(" ", 1)[1]) for line in log.splitlines() if line.startswith("host_closed ")]
        assert screen["hidden"] and screen["submitted"] == screen["presented"] == frames
        assert screen["extent"] == [320, 180] and "simulated poses" in log
        return out

    # Export each prefix of the same trajectory. Only the selected body X
    # reaches the instance transform in this graph. Reapply those observed
    # values through a recording with identical display times and view poses.
    track = []
    previous = b""
    positions = []
    for n in range(1, 4):
        physical = render(scene, f"physical-{n}", n)
        released = (physical/"released.rgba").read_bytes()
        assert len(released) == n*160*96*8 and released.startswith(previous)
        previous = released
        x = struct.unpack_from("<f", (physical/"actors.instances.bin").read_bytes(), 128+12)[0]
        positions.append(x)
        initial = struct.unpack("<f", struct.pack("<f", .4))[0]
        track.append(dict(t=0 if n == 1 else .075+(n-1)/90, words=[0]*28+words(0, 0, 0, 1, x-initial, 1.18, .23)))
    assert .001 < positions[0] < positions[1] < positions[2] < .3, positions
    del scene["physics"]
    scene["tables"].append(dict(unit="actors", port="poses", stride=4, samples=track))
    replay = render(scene, "replay", 3)
    assert previous == (replay/"released.rgba").read_bytes()
    assert snapshot(physical) == snapshot(replay)
    ids = (physical/"actors.stereoIds.bin").read_bytes()
    size = 320*180*4
    assert len(ids) == 2*size and ids[:size] != ids[size:]
    views = [(physical/"actors.fixedIds.bin").read_bytes(), ids[:size], ids[size:]]
    coverage = [[view.count(struct.pack("<I", i)) for i in range(101, 104)] for view in views]
    assert min(min(row) for row in coverage) > 300 and len(set(previous)) > 64, coverage
    scene["tables"][0]["samples"].pop()
    held = render(scene, "fixed-light", 3)
    fixed = (held/"released.rgba").read_bytes()
    assert previous != fixed and previous[:-160*96*8] == fixed[:-160*96*8]
    for key in ("actors.fixedIds.bin", "actors.stereoIds.bin", "actors.instances.bin"):
        assert (held/key).read_bytes() == (physical/key).read_bytes()
    relit = []
    for path, samples in (("actors.monitorRaw.bin", views[0]), ("actors.trackedRaw.bin", ids)):
        a, b = (held/path).read_bytes(), (physical/path).read_bytes()
        changed = dict.fromkeys(range(101, 104), 0)
        for i, (owner,) in enumerate(struct.iter_unpack("<I", samples)):
            if a[i*8:i*8+8] != b[i*8:i*8+8]:
                changed[owner] += 1
        assert changed[101] == 0 and min(changed[102], changed[103]) > 100, changed
        relit.append(changed)
    report["stereo"] = {"program": digest((project/"Production.ir.json").read_bytes()), "body_x": positions,
                        "coverage": coverage, "outputs": snapshot(physical), "released": digest(previous), "relit": relit}


def recorded_controls(spec):
    pose = dict(unit="actors", port="poses", stride=4,
                samples=[dict(t=0, words=words(0, 0, 0, 1, -.4, 1.18, .23)+[0]*21)])
    tint = dict(unit="actors", port="tint", stride=16, samples=[
        dict(t=0, words=words(*([1]*12))),
        dict(t=4/120, words=words(*([1]*8), .2, .1, 1, 1))])
    recorded = {k: v for k, v in spec.items() if k not in ("runtime", "physics")}
    recorded["tables"] = [pose, tint]
    return recorded, pose


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--node", default="node")
    for name in ("player", "surface", "host", "manifest", "out"):
        parser.add_argument("--"+name, type=Path, required=True)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=args.out) as temp:
        root = Path(temp)
        project = root/"project"
        project.mkdir()
        spec = build(args, project)
        recorded, pose = recorded_controls(spec)
        report = {}
        cold(args, root, project, spec, recorded, report)
        mixed(args, root, project, spec, recorded, pose, report)
        stereo(args, root, project, report)
        live(args, root, project, spec, report)
        streamed(args, root, project, report, run, checked, snapshot)
        save(args.out/"report.json", report)
        print(json.dumps(report))


if __name__ == "__main__":
    main()
