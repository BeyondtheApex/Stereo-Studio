"""Vulkan player smoke test for color tags, stereo files and camera depth selection."""
import argparse
import json
import subprocess
from pathlib import Path

import OpenEXR

from sequence_decode import check, decode
from verify import read_png, validate_take


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("exe", type=Path)
    p.add_argument("out", type=Path)
    p.add_argument("--validate", action="store_true")
    options = p.parse_args()
    out = options.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    root = Path(__file__).resolve().parents[2]
    program = root / "creation/relay.ir.json"
    ir = json.loads(program.read_bytes())
    ir["output"]["exr"] = False
    disabled = out / "no-exr.ir.json"
    disabled.write_text(json.dumps(ir), encoding="utf-8")

    def run(label, source, *args, reject=False):
        cmd = [options.exe.resolve(), "--program", source, "--headless", "--frames", "1",
               "--exact", "--size", "192x112", "--shadow", "512", "--depth", *args]
        if source == disabled:
            # The generated IR lives in an otherwise empty test directory.
            # A packaged player may only have assets beside its own program.
            cmd.extend(["--avatar", root / "assets/characters/studio.glb"])
        if options.validate:
            cmd.append("--validate")
        proc = subprocess.run(cmd, cwd=out, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
        (out / f"{label}.log").write_bytes(proc.stdout)
        log = proc.stdout.decode("utf-8", errors="replace")
        if reject:
            check(proc.returncode != 0 and "--depth requires output.exr" in log, log[-600:])
        else:
            check(proc.returncode == 0 and "Vulkan errors=0 warnings=0" in log, log[-600:])

    run("rejected", disabled, "--capture", "rejected", reject=True)
    check(not (out / "rejected").exists(), "failed configuration should not start a take")
    run("display", disabled, "--shot", "display.png")
    run("stereo", program, "--shot", "still.png", "--sequence", "frames", "--capture", "take")
    for suffix in ("", "-right"):
        first = decode(out / f"display{suffix}.png", allow_stb=True)
        second = decode(out / f"still{suffix}.png", allow_stb=True)
        frame = decode(out / "frames" / f"f000000{suffix}.png")
        check(first == second == frame, f"RGBA values changed between outputs for {suffix or 'left'}")
    take, = (out / "take").glob("take-*")
    validate_take(take)
    folder, = take.glob("f*")
    with OpenEXR.File(str(folder / "linear.exr"), separate_channels=True) as image:
        check(len(image.parts) == 2, "missing eye")
        for i, eye in enumerate(("left", "right")):
            header = image.parts[i].header
            check(header["view"] == eye, "view order")
            check(header["colorInteropID"] == "lin_rec709_scene", "wrong linear color metadata")
            check("Z" in image.parts[i].channels, "missing depth")
            read_png(folder / f"{eye}.png", require_color=True)
    print("Color tags, stereo frame and still RGBA, scene-linear EXR, camera previews and depth checks passed")


if __name__ == "__main__":
    main()
