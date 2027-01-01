"""Exercise valid JSON at the exact per-domain budgets via both launcher layers."""
import argparse
import json
from pathlib import Path
from tempfile import TemporaryDirectory

from graph_package import ROOT, run
from bundle import check, sha
from launcher.freeze import ENTRY, RECEIPT

SOURCE = ROOT/"tests/gpu/renderer"
HERE = Path(__file__).resolve().parent
MIB = 1 << 20


def exercise(args, root):
    project = root/"项目"
    project.mkdir()
    entry = project/"project.ts"
    entry.write_text("""import type {Project} from 'studio/launcher'
export default {program:'case.ir.json',solver:'none',launch:{device:{headless:true}}} satisfies Project
""", encoding="utf8")
    program = project/"case.ir.json"
    tool = ROOT/"authoring/build.mjs"
    run(args.node, tool, HERE/"inside-none.ts", "--project-root", HERE, "--out", program, cwd=root)
    scene = program.read_bytes()
    run(args.node, tool, ROOT/"tests/compute/buffers.ts", "--out", program, cwd=root)
    compute = program.read_bytes()
    run(args.node, tool, "--renderer", SOURCE/"Triangle.ts", "--shaders", SOURCE/"shaders.json",
        "--out", program, cwd=root)
    graph = program.read_bytes()
    session = json.dumps(dict(format="studio-render-session", version=2, pipelines=[
        dict(name="view", trigger="display", graph=json.loads(graph), slots=3, links=[])])).encode()
    for kind, data, limit in (("scene", scene, 32*MIB-1), ("compute", compute, 32*MIB-1),
                              ("renderer", graph, 128*MIB), ("session", session, 128*MIB)):
        # JSON whitespace varies only the byte length, not the underlying work.
        with program.open("wb") as f:
            f.write(data)
            padding = b" "*MIB
            while f.tell() < limit:
                f.write(padding[:limit-f.tell()])
        check(program.stat().st_size == limit, "Wrong document size")
        command = [args.node, ROOT/"tools/launcher/launch.mjs", entry, "--prepare", "--bin", args.bin]
        accepted = root/kind
        run(*command, "--out", accepted, cwd=root)
        receipt = accepted/RECEIPT
        request = json.loads(receipt.read_bytes())
        check(request["program"]["sha256"] == sha(program), "Wrong launch fingerprint")
        with program.open("ab") as f:
            f.write(b"\n")
        denied = root/("denied-"+kind)
        small = limit < 32*MIB
        run(*command, "--out", denied, cwd=root, reject="Invalid document size" if small else "Invalid input")
        check(not denied.exists(), "Failed preparation published an oversized document")
        # Keep the digest valid when bypassing the SDK, so the native reader
        # must independently enforce its own limit before creating a device.
        request["program"]["sha256"] = sha(program)
        receipt.write_text(json.dumps(request), encoding="utf8")
        run(args.bin/ENTRY, "--check", receipt, cwd=root,
            reject="Program missing or too large" if small else "empty or oversized file")
        print(kind, "accepted", limit, "rejected", limit+1, "SDK and native", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--node", default="node")
    args = parser.parse_args()
    args.bin = args.bin.resolve(strict=True)
    with TemporaryDirectory(prefix="studio-document-size-") as temp:
        exercise(args, Path(temp))
