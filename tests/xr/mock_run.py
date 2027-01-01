"""Launch a finite engine replay only against the local CMake test runtime."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess


def test_environment(manifest,out,no_haptics=False):
    runtime=manifest.resolve(strict=True)
    config=json.loads(runtime.read_text(encoding="utf-8-sig"))["runtime"]
    library=Path(config["library_path"]).resolve(strict=True)
    if (config.get("name")!="Studio test runtime" or library.parent!=runtime.parent or
            library.name.lower() not in {"studio_xr_sim.dll","libstudio_xr_sim.so"}):
        raise ValueError("Only the private Studio test runtime built by tests/xr is accepted")
    # Environment changes are local to this subprocess. Do not use setx or mutate OpenXR settings.
    env={key:value for key,value in os.environ.items() if not key.startswith("STUDIO_TEST_XR_")}
    env.update(XR_RUNTIME_JSON=str(runtime),STUDIO_TEST_XR_APP_HANDS="1",
               STUDIO_TEST_XR_APP_TRACE=str(out/"device.jsonl"))
    if no_haptics: env["STUDIO_TEST_XR_NO_HAPTICS"]="1"
    if "VULKAN_SDK" in env:
        env["VK_ADD_LAYER_PATH"]=str(Path(env["VULKAN_SDK"])/"Bin")
    return env


def run(engine,runtime,program,out,no_haptics=False,observe=False,views=False,profile=False,interpolate=False):
    engine=engine.resolve(strict=True)
    ir=program.resolve(strict=True)
    out=out.resolve()
    env=test_environment(runtime,out,no_haptics)
    out.mkdir(parents=True,exist_ok=False)
    cmd=[str(engine),"--headless","--xr","--program",str(ir),"--frames","24","--validate",
         "--input-log",str(out/"input.jsonl"),"--events",str(out/"events.jsonl"),"--metrics",str(out/"frames.csv")]
    if profile:
        cmd.append("--profile")
    if interpolate:
        cmd.append("--interpolate-physics")
    if observe:
        cmd.extend(("--actors",str(out/"actors.csv"),"--mesh-audit",str(out/"mesh.csv"),
                    "--sequence",str(out/"images")))
    if views:
        cmd.extend(("--views",str(out/"views.csv")))
    print("run",out)
    with (out/"engine.log").open("xb") as log:
        result=subprocess.run(cmd,cwd=out,env=env,stdout=log,stderr=subprocess.STDOUT,timeout=90)
    if result.returncode:
        raise RuntimeError(f"engine returned {result.returncode}, see {out/'engine.log'}")
    if not (out/"device.jsonl").is_file():
        raise RuntimeError("test runtime did not publish the independent input trace")
    if observe and (len(list((out/"images").glob("*.png")))!=48 or
                    not all((out/name).is_file() for name in ("mesh.csv","actors.csv"))):
        raise RuntimeError("missing stereo images or geometry diagnostics")
    if views and not (out/"views.csv").is_file():
        raise RuntimeError("missing stereo view log")


def arguments(*,authoring=False):
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine",type=Path,required=True)
    parser.add_argument("--runtime",type=Path,required=True)
    source=parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--program",type=Path)
    if authoring:
        source.add_argument("--node",type=Path,help="Compile the deterministic controller fixture")
    parser.add_argument("--out",type=Path,required=not authoring,help="A new directory. Existing runs are never reused.")
    return parser


if __name__=="__main__":
    parser=arguments()
    parser.add_argument("--no-haptics",action="store_true")
    parser.add_argument("--profile",action="store_true")
    parser.add_argument("--interpolate",action="store_true")
    parser.add_argument("--observe",action="store_true",help="Save stereo sequence, actors and mesh witnesses")
    parser.add_argument("--views",action="store_true",help="Record the two actual world-to-clip matrices")
    run(**vars(parser.parse_args()))
