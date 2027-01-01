"""Exercise retained graphics inputs through a world and shader replacement."""
import argparse
import copy
import json
from pathlib import Path
import shutil
import sys
import tempfile

from playback import ROOT, TESTS, require, run

sys.path.insert(0, str(ROOT / "tests" / "gpu"))
from check_frozen import check


def exercise(native, node, cases, out):
    base = json.loads((cases / "camera-only.ir.json").read_bytes())
    for fixture in ("encoder", "algorithm-tone"):
        shutil.copy2(cases / (fixture + ".ir.json"), out)
    if (cases / ".studio").is_dir():
        shutil.copytree(cases / ".studio", out / ".studio")

    def build(mode):
        path = out / (mode + ".ir.json")
        settings = out / "mode.txt"
        settings.write_text(mode, encoding="ascii")
        run(node, ROOT / "authoring/build.mjs", TESTS / "batches.ts",
            "--asset", "mode=" + str(settings), "--out", path)
        return json.loads(path.read_bytes())["compute"]

    def capture(name, plan=None):
        scene = dict(base)
        if plan is not None:
            scene["compute"] = plan
        path = out / "camera-only.ir.json"
        path.write_text(json.dumps(scene), encoding="utf8")
        dest = out / name
        dest.mkdir()
        copied, shots = check(native, out, dest)
        return copied, shots[6][2], shots[26]

    arrays = build("arrays")
    indexed = build("indexed")
    stride = arrays["buffers"][0]["stride"]
    control, empty, second = capture("empty")
    expected = {0: empty}
    observed = {}

    def compare(label, plan, extra, mask):
        copied, first, fresh = capture(label, plan)
        require(copied == control + extra, (label, copied, control, extra))
        require(fresh == second, label + " leaked into the replacement")
        require(first == expected.setdefault(mask, first), label + " coverage mismatch")
        observed[label] = dict(bytes=extra, mask=mask, files=first)

    # The disjoint mask detects copies that include the unused middle.
    for mask in (1, 3, 5, 7):
        direct = copy.deepcopy(arrays)
        direct["buffers"] = direct["buffers"][:2]
        direct["steps"] = direct["steps"][:1]
        direct["draws"] = [
            dict(name=f"part{i}", vertices=dict(resource="vertices", offset=i*3*stride, bytes=3*stride))
            for i in range(3) if mask & (1 << i)]
        compare(f"direct_{mask}", direct, len(direct["draws"])*3*stride, mask)
    require(all(len({shot[name] for shot in expected.values()}) == 5 for name in empty),
            "Missing individual triangles in exposure")
    # Share all vertices between direct draws and overlap two immutable index ranges.
    shared = copy.deepcopy(direct)
    spec = copy.deepcopy(shared["buffers"][1])
    spec.update(name="shared", life="static", words=list(range(9)))
    shared["buffers"].append(spec)
    shared["draws"] = [
        dict(name=f"pair{i}", vertices=dict(resource="vertices", offset=0, bytes=9*stride),
             indices=dict(resource="shared", offset=i*12, bytes=24)) for i in range(2)]
    compare("shared", shared, 9*stride + 36, 7)

    for mode, source in (("arrays", arrays), ("indexed", indexed)):
        # The source stream has a prefix and padding. Only checked records,
        # the bounded count and the exact vertex/index views should survive.
        extra = 9*stride + (36 if mode == "indexed" else 0) + 3*24
        fixed = copy.deepcopy(source)
        fixed["draws"][0]["indirect"]["batch"].pop("count")
        fixed["buffers"].pop()
        compare(mode + "_fixed", fixed, extra, 7)
        for count, bad, mask in ((3, 9, 7), (2, 9, 3), (3, 1, 5), (4, 9, 0), (0, 9, 0)):
            plan = copy.deepcopy(source)
            plan["steps"][1]["params"][:2] = [count, bad]
            compare(f"{mode}_{count}_{bad}", plan, extra + 4, mask)
    # Leave a validated installation for the separate, uninstrumented timing run.
    (out / "camera-only.ir.json").write_text(json.dumps(dict(base, compute=indexed)), encoding="utf8")
    results = dict(baseBytes=control, stride=stride, cases=observed)
    (out / "verified.json").write_text(json.dumps(results, indent=2) + "\n", encoding="utf8")
    print(f"{len(observed)} retained plans match, {control} control bytes, {stride} bytes per vertex")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native", type=Path, required=True)
    parser.add_argument("--node", required=True)
    parser.add_argument("--cases", type=Path, required=True)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    paths = args.native.resolve(), args.node, args.cases.resolve()
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
        exercise(*paths, args.output.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="studio-frozen-compute-") as temp:
            exercise(*paths, Path(temp))
