"""Offline cooking, relocation, shared initializer, raw GPU values and fail-closed admission."""
import argparse
import copy
import csv
import hashlib
import json
from pathlib import Path
import shutil
import struct
import sys
import tempfile

from playback import ROOT, TESTS, require, run

sys.path.insert(0, str(ROOT / "tools"))
import workloads


def exercise(player, node, folder):
    compiler = (node, ROOT / "authoring/build.mjs")
    out = folder / "source"
    source = out / "shared.ir.json"
    run(*compiler, TESTS / "packed.ts", "--out", source)
    run(*compiler, "--verify", source)
    spec = json.loads(source.read_bytes())
    plan = spec["compute"]
    buf, atlas = plan["buffers"][0], plan["images"][0]
    count = 16384
    table = [(i*2654435761+0x80ff0001) % (1<<32) for i in range(count)]
    raw = struct.pack(f"<{count}I", *table)
    combined = struct.pack(f"<{count}I", *((a+3*b) % (1<<32) for a,b in zip(table, reversed(table))))
    key = hashlib.sha256(raw).hexdigest()
    require("words" not in buf and "words" not in atlas and
            buf["blob"]==atlas["blob"]==dict(sha256=key, wordCount=count), "Expected a shared word file")
    data_path = out / ".studio/compute" / (key+".bin")
    require(list(data_path.parent.glob("*.bin"))==[data_path] and data_path.read_bytes()==raw,
            "Initializer encoding, order or deduplication")
    frozen = workloads.shader_files(source, spec, {})
    require(sum(k.suffix==".bin" for k in frozen)==1 and data_path in frozen.values(), "Missing frozen blob")
    moved = folder / "moved"
    moved.mkdir()
    for relative, origin in frozen.items():
        target = moved / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(origin, target)
    program = moved / "play.ir.json"
    shutil.copy2(source, program)
    out.rename(folder / "unavailable")
    run(*compiler, "--verify", program)
    table_path = moved / "samples.csv"
    player_flags = (player, "--headless", "--validate", "--frames", 7)
    target = moved / "results"
    log = run(*player_flags, "--program", program, "--metrics", table_path, "--readback", target)
    (moved / "check.log").write_text(log, encoding="utf8")
    require("Vulkan errors=0 warnings=0" in log and "submissions=7" in log, log)
    with table_path.open(encoding="utf-8-sig",newline="") as f:
        rows=list(csv.DictReader(f))
    require(len(rows)==7 and all(int(i["upload_bytes"])==len(raw)*2 for i in rows) and
            all(i["readback_bytes"]=="0" for i in rows[:-1]) and
            int(rows[-1]["readback_bytes"])==len(raw)*3, "Unexpected repeated data transfer")
    for name, expected in (("combined",combined), ("raw",raw), ("planes",raw)):
        require((target / (name+".bin")).read_bytes()==expected, name+" content mismatch")

    block = moved / data_path.relative_to(out)
    def reject(name, bad, offline, native):
        path = moved / (name+".ir.json")
        path.write_text(json.dumps(bad), encoding="utf8")
        run(*compiler, "--verify", path, reject=offline)
        run(*player_flags, "--program", path, reject=native)

    for name, bits, why in [("missing",None,"Missing word file"), ("short",raw[:-4],"Invalid word file size"),
                            ("long",raw+bytes(4),"Invalid word file size"),
                            ("damaged",raw[:-1]+bytes([raw[-1]^1]),"Damaged word file")]:
        if bits is None:
            block.unlink()
        else:
            block.write_bytes(bits)
        reject(name, spec, "missing or damaged word file", why)
    block.write_bytes(raw)
    for name, edit, why in [
        ("two", lambda b:b.update(words=[0]), "ambiguous"),
        ("invalid", lambda b:b["blob"].update(sha256="../"+"0"*61), "invalid"),
        ("count", lambda b:b["blob"].update(wordCount=count-1), "size|static"),
        ("zero", lambda b:b["blob"].update(wordCount=0), "wordCount|word file"),
    ]:
        bad = copy.deepcopy(spec)
        edit(bad["compute"]["buffers"][0])
        reject(name, bad, why, why)
    unknown = copy.deepcopy(spec)
    unknown["compute"]["buffers"][0]["blob"]["byteCount"] = len(raw)
    reject("unknown", unknown, "program/compute/buffers/0/blob/byteCount .*additional properties", r"Unknown field in WordFile at compute\.buffers\[0\]\.blob\.byteCount")
    different = copy.deepcopy(spec)
    other = different["compute"]["images"][0]
    other["width"] //= 2
    other["blob"]["wordCount"] //= 2
    reject("conflict", different, "conflicting", "conflicting")
    run(*compiler, "--verify", program)
    quiet = run(*player_flags, "--program", program)
    require("readback_bytes=0" in quiet.split(), "Unexpected automatic readback")
    print("Verified two typed initializers, one relocated block, 196608 bytes and ten rejection controls")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--node",default=shutil.which("node"))
    parser.add_argument("--player",type=Path,required=True)
    parser.add_argument("--output",type=Path)
    args=parser.parse_args()
    if args.output:
        args.output.mkdir(exist_ok=False, parents=True)
        exercise(args.player.resolve(),args.node,args.output.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="word-file-") as temp:
            exercise(args.player.resolve(),args.node,Path(temp))
