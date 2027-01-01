"""Real GPU deployment test, called after baking the external and reference graphs."""
from __future__ import annotations

import json
import os
from pathlib import Path
import re
import subprocess
import sys
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[4]/"tools"))
import renderer_packages as kit
from bundle import sha


def moved(exe: Path, single: Path, control: Path):
    exe = exe.resolve(strict=True)
    proof = {"host": sha(exe)}
    with TemporaryDirectory(prefix="render-pass-") as temp:
        root = Path(temp)
        cwd = root/"empty"
        cwd.mkdir()

        def inspect(doc, damaged=False):
            result = subprocess.run([exe, os.path.relpath(doc, cwd), "--validate"], cwd=cwd,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    encoding="utf8", errors="replace", timeout=60)
            text = result.stdout
            outputs = [line for line in text.splitlines() if line.startswith("output ")]
            if damaged:
                if result.returncode != 1 or "digest mismatch" not in text or outputs:
                    raise RuntimeError("Did not reject the changed implementation before output\n"+text[-700:])
                return
            if result.returncode or not outputs or "Validation Error" in text:
                raise RuntimeError("Cannot run the selected renderer package\n"+text[-1700:])
            counters = dict(re.findall(r"\b(\w+)=(\d+)", text))
            stable = ("validation", "libraries", "instances", "calls", "submitted", "resets", "draws",
                      "dispatches", "submissions", "uploads", "readback", "copies", "images", "buffers")
            if counters.get("validation") != "1":
                raise RuntimeError("Renderer deployment check must enable device validation")
            return outputs, {key: int(counters[key]) for key in stable}

        def deploy(plan, label, expected):
            # Build a disposable copy. Neither the caller's project nor its
            # implementation is ever renamed, edited or used as a fallback.
            source = root/(label+"-source")
            kit.freeze(plan, source)
            (source/"unused.dll").write_bytes(b"not a module")
            (source/"unused.json").write_text("not a manifest")
            initial = inspect(source/kit.PROGRAM)
            release = root/(label+"-release")
            kit.freeze(source/kit.PROGRAM, release)
            installed = root/label
            release.rename(installed)
            source.rename(root/(label+"-offline"))
            info = kit.verify(installed)
            if len(info["passes"]) != expected or any(name.startswith("unused.") for name in info["files"]):
                raise RuntimeError("Deployment selected the wrong rendering modules")
            if sha(plan) != info["files"][kit.PROGRAM]["sha256"]:
                raise RuntimeError("Deployment rewrote the immutable graph")
            outputs, work = inspect(installed/kit.PROGRAM)
            if (outputs, work) != initial or work["libraries"] != expected:
                raise RuntimeError(f"Relocation changed {label} readbacks or work: {work} vs {initial}")
            if expected:
                name, = info["passes"]
                manifest = installed/name
                dll = json.loads(manifest.read_bytes())["library"]["file"]
                with (manifest.parent/dll).open("ab") as file:
                    file.write(b"invalid candidate")
                inspect(installed/kit.PROGRAM, damaged=True)
            proof[label] = dict(files=len(info["files"]), work=work, outputs=outputs, passes=info["passes"])
            return outputs

        actual = deploy(single, "selected", 1)
        reference = deploy(control, "reference", 0)
        if actual != reference or list(cwd.iterdir()) or sha(exe) != proof["host"]:
            raise RuntimeError("Moved render pass diverged from the reference or changed the host")
        print("Portable render pass", json.dumps(proof, sort_keys=True), flush=True)
        return proof


if __name__ == "__main__":
    moved(*map(Path, sys.argv[1:]))
