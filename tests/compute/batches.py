"""Compare GPU-counted, fixed-count and direct stereo draw coverage."""
import argparse
import copy
import json
import os
from pathlib import Path
import re
import shutil
import tempfile

from playback import ROOT, SCENES, require, run


def exercise(player, node, out):
    def render(name, scene, reject=None):
        program = out / (name+".ir.json")
        program.write_text(json.dumps(scene), encoding="utf8")
        shot = out / (name+".png")
        trace = run(player, "--program", program, "--headless", "--validate", "--frames", 5,
                    "--size", "512x288", "--shadow", 256, "--no-capture", "--shot", shot,
                    env={**os.environ, "STUDIO_GPU_TRACE": "1"}, reject=reject)
        (out/(name+".log")).write_text(trace, encoding="utf8")
        if reject:
            # The authoring checker and the player admit independently.
            run(node, ROOT/"authoring/build.mjs", "--verify", program,
                reject="stride|range|count buffers|cannot overwrite|checked draw")
            require(not shot.exists(), "Invalid draw plan made it to graphics")
            return
        require("Vulkan errors=0 warnings=0" in trace and trace.count("submissions=1 draws=")==5, trace)
        if "compute" in scene:
            work = re.findall(r"gpu_geometry frame=\d+ uploads=(\d+) peak_bytes=\d+ readback_bytes=(\d+)", trace)
            require(len(work)==5 and all(int(a)==int(b)==0 for a,b in work), "Unexpected host transfers")
        return (shot.read_bytes(), (out/(name+"-right.png")).read_bytes())

    def build(mode):
        settings = out/"mode.txt"
        settings.write_text(mode, encoding="ascii")
        path = out/(mode+".ir.json")
        run(node, ROOT/"authoring/build.mjs", SCENES/"batches.ts", "--asset", "mode="+str(settings),
            "--out", path)
        return json.loads(path.read_bytes())

    base = build("arrays")
    clear = dict(base)
    clear.pop("compute")
    empty = render("empty", clear)
    expected = {}
    for mask in (1, 3, 5, 7):
        direct = copy.deepcopy(base)
        plan = direct["compute"]
        stride = plan["buffers"][0]["stride"]
        plan["buffers"] = plan["buffers"][:2]
        plan["steps"] = plan["steps"][:1]
        plan["draws"] = [dict(name=f"part{i}", vertices=dict(resource="vertices",
                         offset=i*3*stride, bytes=3*stride)) for i in range(3) if mask&(1<<i)]
        expected[mask] = render(f"direct_{mask}", direct)
    require(all(len({empty[eye], *(x[eye] for x in expected.values())})==5 for eye in range(2)),
            "Missing single-batch visibility or unusable reference")
    for mode, source in [("arrays",base), ("indexed", build("indexed"))]:
        fixed = copy.deepcopy(source)
        fixed["compute"]["draws"][0]["indirect"]["batch"].pop("count")
        fixed["compute"]["buffers"].pop()
        require(render(mode+"_fixed", fixed)==expected[7], mode+" fixed-count mismatch")
        for count in (0, 1, 2, 3, 4, 0xffffffff):
            program = copy.deepcopy(source)
            plan = program["compute"]
            plan["steps"][1]["params"][0]=count
            ref = expected[(1<<count)-1] if 0<count<=3 else empty
            require(render(f"{mode}_{count}", program)==ref, f"Wrong GPU count {mode} {count}")
        program = copy.deepcopy(source)
        program["compute"]["steps"][1]["params"][1]=1
        require(render(mode+"_bad_middle", program)==expected[5], "Only invalid command should be dropped")
        for name, why, change in [
            ("stride", "stride", lambda a: a["batch"].update(stride=14)),
            ("size", "Invalid draw arguments", lambda a: a["source"].update(bytes=64)),
            ("max", "capacity|overflow", lambda a: a["batch"].update(maximum=0xffffffff)),
            ("count", "count word", lambda a: a["batch"]["count"]["source"].update(bytes=8)),
            ("alias", "checked count|overwrite", lambda a: a["batch"]["count"].update(checked="counts")),
            ("input", "overwrite", lambda a: a["batch"]["count"]["source"].update(resource="bounded")),
        ]:
            invalid = copy.deepcopy(source)
            change(invalid["compute"]["draws"][0]["indirect"])
            render(mode+"_reject_"+name, invalid, reject=why)
        print(mode, "fixed batch, GPU counts, overflow, bad command and invalid declarations passed", flush=True)


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--player", type=Path, required=True)
    p.add_argument("--node", default=shutil.which("node"))
    p.add_argument("--output", type=Path)
    args = p.parse_args()
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
        exercise(args.player.resolve(), args.node, args.output.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="stereo-batches-") as folder:
            exercise(args.player.resolve(), args.node, Path(folder))
