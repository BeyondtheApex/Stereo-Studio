"""Run a fixed stereo correctness check separately from all performance measurements."""
from __future__ import annotations
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys

from trends import loads, require, source_path
from performance.players import activate, add_arguments, stage, proof_command, replay_stereo


def capture(args):
    path = args.out.resolve()
    source_path(path / "verified.json")
    frozen = args.frozen.resolve()
    require(not path.is_relative_to(frozen), "Keep checks outside the frozen inputs")
    plan = loads.validate(frozen)
    require(len(set(args.cases)) == len(args.cases) and set(args.cases) <= plan["cases"].keys(),
            "Unknown or duplicate workload")
    players,sdk = stage(path,args.reference.resolve(),args.candidate and args.candidate.resolve(),
                        frozen,plan,args.physx_builds,args.provider_transition,args.adapter_builds)
    manifest = dict(exclude_from_trends=True, workload=loads.identity(plan), players=players,
                    caseSources={k:plan["inputs"][plan["cases"][k]["path"]] for k in args.cases},
                    runs=[], checks={})
    if sdk:
        manifest["physx"] = sdk
    settings = plan["settings"]
    env = dict(os.environ, VK_LAYER_VALIDATE_SYNC="1")
    for case in args.cases:
        cfg = plan["cases"][case]
        expected = None
        for tag in "AC":
            folder = path / f"{case}-{tag}"
            folder.mkdir()
            activate(path,manifest,case,tag,plan)
            command = proof_command(folder,settings,cfg)
            log = folder / "output.log"
            with log.open("xb") as f:
                r = subprocess.run(command, cwd=path, env=env, stdout=f, stderr=subprocess.STDOUT, timeout=180)
            require(not r.returncode, f"{folder.name} failed. See {log}")
            evidence = replay_stereo(folder,settings,cfg)
            manifest["runs"].append(dict(name=folder.name,command=command,log=loads.sha(log)))
            expected = expected or evidence
            for key,value in expected.items():
                require(value == evidence[key], f"Different {key} in {case} stereo replay")
            print(folder.name, len(evidence["images"]), "stereo layers", flush=True)
        manifest["checks"][case] = expected
    require(all(loads.sha(path / name) == sha for name, sha in plan["inputs"].items()),
            "Assets changed during checks")
    (path / "verified.json").write_text(json.dumps(manifest,indent=2,allow_nan=False)+"\n",encoding="utf8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    add_arguments(parser)
    parser.add_argument("--cases", nargs="+", default=["rigid","mixed","cast"])
    try:
        capture(parser.parse_args())
    except (KeyError,ValueError,OSError,subprocess.TimeoutExpired) as error:
        sys.exit(str(error))
