"""Round-trip the standalone capture writer and challenge the independent exposure CLI."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

import numpy as np
import OpenEXR
import tifffile

from verify import check, validate_take


def test(executable, output):
    generated = subprocess.run([executable, output], capture_output=True, text=True, timeout=25)
    check(generated.returncode == 0, generated.stderr)
    folders = dict(line.split("=",1) for line in generated.stdout.splitlines())
    ref, take, rejected = (output/folders[k] for k in ("reference","exposures","rejections"))
    source = validate_take(ref)
    rows = validate_take(take)
    errors = validate_take(rejected)
    check([e["status"] for e in errors] == ["invalid"]*15+["dropped","written"], "bad shutter diagnostics")
    check(all("shutter" not in e and "shutter" in e["reason"] for e in errors[:15]),
          "invalid shutter in the journal")
    check(errors[-2]["shutter"] == errors[-1]["shutter"], "dropped exposure metadata missing")
    check(len(source)==4 and len(rows)==10, "unexpected image count")
    for i,r in enumerate(rows):
        master = OpenEXR.File(str(take/r["path"]/"linear.exr"),separate_channels=True)
        shutter = r.get("shutter")
        check((i==3) == (shutter is None), "legacy capture unexpectedly implies motion")
        for eye, part in zip(r["eyes"],master.parts):
            header = part.header
            with tifffile.TiffFile(take/r["path"]/(eye+".dng")) as tif:
                description = tif.pages[0].description
            if shutter is None:
                check("exposureIndex=" not in description, "legacy DNG header changed")
                check(not any(key.startswith("studioShutter") or key=="studioExposureIndex" for key in header),
                      "legacy EXR header changed")
                continue
            check(json.loads(header["studioShutter"])==shutter, f"view {eye} shutter JSON")
            check(header["studioExposureIndex"]==str(shutter["exposureIndex"]), "lost 64-bit identity")
            check("studioDepthTimeSeconds" in header if r["depthMeters"] else "studioDepthTimeSeconds" not in header,
                  "unexpected depth timestamp")
            check(f'exposureIndex={shutter["exposureIndex"]}' in description and
                  f'shutterTaps={len(shutter["taps"])}' in description, "DNG shutter metadata")
        if i==5:
            check(len(shutter["taps"])==128 and shutter["taps"][-1]["weight"]==1/128, "128-tap limit")
        if i==4:
            check(len(shutter["taps"])==1 and shutter["taps"][0]["seconds"]==r["timeSeconds"]
                  and shutter["closeSeconds"]<0, "clamped window")
    for eye in ["left","right"]:
        codes = [tifffile.imread(take/r["path"]/(eye+".dng")) for r in rows]
        for i in (1,3,4,5):
            np.testing.assert_array_equal(codes[0],codes[i],err_msg=f"{eye} exposure noise drift at index {i}")
        check(not np.array_equal(codes[0],codes[2]), "exposureIndex upper bits ignored")
    def cli(index, status, *args, source_take=take):
        script = Path(__file__).parent/"exposure_check.py"
        selection = ["--index",str(index)] if index is not None else ["--all"]
        run = subprocess.run([sys.executable,"-B",script,"--take",source_take,*selection,*args],
                             capture_output=True, text=True, timeout=20)
        check(run.returncode==status, f"exposure CLI #{index} expected {status}, {run.stdout} {run.stderr}")
        return json.loads(run.stdout) if status!=2 else run.stderr
    refs = ("--reference-take",ref)
    match = cli(0,0,*refs)
    check(match["matched"] and match["rgbaDifferent"]==0 and match["rgbaSamples"]==48*32*2*4
          and match["depthSamples"]==48*32*2 and match["exposureIndex"]==9007199254741037,
          "weighted HDR / alpha / anchor depth reference")
    a, anchor, b, c = [ref/r["path"]/"linear.exr" for r in source]
    direct = cli(1,0,"--anchor",anchor,"--samples",a,b,c)
    check(direct["matched"] and direct["frame"]!=match["frame"],"independent frame IDs")
    drift=cli(6,0,*refs)
    check(drift["maxHalfUlp"]==1 and drift["aboveNearest"]==drift["towardZeroDifferent"]==1,
          "one half ULP tolerance with bias diagnostics")
    check(cli(6,1,*refs,"--max-half-ulp","0")["rgbaOutsideTolerance"]==1, "strict half ULP mismatch")
    delta = cli(7,1,*refs)
    check(delta["maxHalfUlp"]==2 and delta["rgbaOutsideTolerance"]==1
          and delta["worst"]["x"]==31 and delta["worst"]["eye"]=="left", "missed changed pixel")
    z = cli(8,1,*refs)
    check(z["depthBitMismatches"]==1 and z["depthFirst"]["x"]==7 and z["rgbaDifferent"]==0, "missed depth bit")
    check(cli(9,0,"--samples",a,b,c)["depthSamples"]==0, "depth-free capture")
    check("reference time" in cli(0,2,"--anchor",anchor,"--samples",a,c,b), "wrong tap order accepted")
    check("instantaneous anchor" in cli(0,2,"--samples",a,b,c), "missing anchor accepted")
    check("need 3" in cli(0,2,"--anchor",anchor,"--samples",a,b), "incomplete refs accepted")
    with tempfile.TemporaryDirectory(dir=output) as folder:
        # Select a reference-compatible sub-take containing independent good
        # samples plus a pixel error and an anchor-depth error.
        folder=Path(folder)
        with (folder/"manifest.jsonl").open("w",encoding="utf-8") as journal:
            for index,i in enumerate((0,1,6,7,8)):
                item=dict(rows[i],index=index)
                shutil.copytree(take/item["path"],folder/item["path"])
                (folder/item["path"]/"frame.json").write_text(json.dumps(item),encoding="utf-8")
                journal.write(json.dumps(item)+"\n")
        batch=cli(None,1,*refs,source_take=folder)
        check(batch["count"]==5 and batch["rgbaOutsideTolerance"]==batch["depthBitMismatches"]==1
              and batch["rgbaDifferent"]==2 and batch["aboveNearest"]==2, "batch summary")
    check("gap at submission" in cli(None,2,*refs,source_take=rejected), "unreported gaps in --all")
    print("PASS shutter provenance, stable noise, legacy mode, HDR RGBA, per-tap timing and bit-exact Z")


if __name__=="__main__":
    test(sys.argv[1],Path(sys.argv[2]))
