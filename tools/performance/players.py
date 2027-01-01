"""Stage and verify one controlled difference between two release packages.

The default comparison varies only the executable. A PhysX transition keeps
that executable fixed, pins both source revisions and changes only the four
SDK DLLs. An API transition additionally pins the provider adapter. Its
results must live in an independent cohort. A separate adapter build fixes
all four SDK files and their source revision, varying only studio_physx.dll.
"""
from __future__ import annotations
import csv
import re
import shutil
import struct
from pathlib import Path

import workloads as loads
from build_sdk import MODULES as PHYSX, verify_release
from workloads import require, identity as signature


def player(exe):
    require(exe.is_file() and exe.suffix.lower()==".exe", f"Expected a release player at {exe}")
    root=exe.parent
    libraries=sorted(root.glob("*.dll"))
    shaders=loads.deployed_shaders(root)
    require(libraries and shaders,f"No libraries or shaders under {root}")
    return {p.relative_to(root).as_posix():loads.sha(p) for p in (exe,*libraries,*shaders)}


def executable(files):
    hashes=[v for k,v in files.items() if k.endswith(".exe")]
    require(len(hashes)==1 and re.fullmatch("[0-9a-f]{64}",hashes[0]),"Invalid player fingerprint")
    return hashes[0]


PROVIDER="studio_physx.dll"


def kind(sdk):
    if "adapter" in sdk["A"]:
        return "adapter"
    return "solver" if "provider" in sdk["A"] else "physx"


def varied(sdk):
    if sdk and kind(sdk)=="adapter":
        return (PROVIDER,)
    return (*PHYSX, PROVIDER) if sdk and kind(sdk)=="solver" else PHYSX


def components(files,sdk=None):
    return {k:files[k] for k in varied(sdk)}


def provider_identity(directory,baseline=None):
    pin=loads.read(directory/"provider.json")
    keys={*PHYSX,PROVIDER}
    require(set(pin)=={"revision","modules"} and set(pin["modules"])==keys,
            "Incomplete provider identity")
    files={k:loads.sha(directory/k) for k in keys}
    require(files==pin["modules"] and (baseline is None or all(baseline.get(k)==files[k] for k in keys)),
            "Provider or SDK differs from recorded installation")
    return directory,dict(revision=pin["revision"],dll=files["PhysX_64.dll"],provider=files[PROVIDER]),files


def sdk_identity(root, *, baseline=None):
    directory, revision, hashes = verify_release(root, legacy_baseline=baseline is not None)
    if baseline is not None:
        require(hashes==components(baseline),"Baseline player does not use the pinned PhysX build")
    return directory,dict(revision=revision,dll=hashes["PhysX_64.dll"]),hashes


def check_components(players,sdk):
    require(set(players)==set("ABC") and players["A"]==players["B"],"Different package controls")
    a,c=players["A"],players["C"]
    if sdk is None:
        runtime={k:v for k,v in a.items() if not k.endswith(".exe")}
        require(runtime and runtime=={k:v for k,v in c.items() if not k.endswith(".exe")},
                "DLL or shader changes need an independent comparison")
        require(executable(a)!=executable(c),"A/A alone is not a candidate change")
        return
    require(set(sdk)==set("AC") and set(a)==set(c) and all(a[k]==c[k] for k in a if k not in varied(sdk))
            and executable(a)==executable(c), "SDK comparison changed the player, shaders or another library")
    field={"solver":"provider", "adapter":"adapter"}.get(kind(sdk))
    keys={"revision","dll"} | ({field} if field else set())
    modules=(*PHYSX,PROVIDER) if field else PHYSX
    for tag,files in (("A",a),("C",c)):
        pin=sdk[tag]
        require(set(pin)==keys and all(re.fullmatch("[0-9a-f]{64}",files.get(k,"")) for k in modules)
                and (not field or pin[field]==files[PROVIDER]) and re.fullmatch("[0-9a-f]{40}",pin["revision"])
                and pin["dll"]==files["PhysX_64.dll"],"Wrong PhysX component identity")
    if field:
        require(sdk["A"][field]!=sdk["C"][field], "Use --physx-builds with a fixed adapter")
    if field=="adapter":
        require(sdk["A"]["revision"]==sdk["C"]["revision"], "Adapter comparison changed the SDK revision")
        return
    require(sdk["A"]["revision"]!=sdk["C"]["revision"] and sdk["A"]["dll"]!=sdk["C"]["dll"],
            "Use distinct PhysX revisions and libraries")


def copy_checked(src,dst,digest):
    dst.parent.mkdir(parents=True,exist_ok=True)
    shutil.copyfile(src,dst)
    require(loads.sha(dst)==digest,f"Contents changed while staging {src}")


def stage(path,base,candidate,frozen,plan,sdk_builds=None,provider_transition=None,adapter_builds=None):
    require(sum(map(bool,(candidate,sdk_builds,provider_transition,adapter_builds)))==1,
            "Choose one executable, SDK, solver or adapter comparison")
    sdk_builds=provider_transition or adapter_builds or sdk_builds
    get_sdk=provider_identity if provider_transition or adapter_builds else sdk_identity
    players={"A":player(base),"C":player(candidate or base)}
    players["B"]=players["A"]
    sdk=None
    if sdk_builds:
        require(len(sdk_builds)==2,"Expected two PhysX build roots")
        sdk={}
        dirs={}
        for tag,build in zip("AC",sdk_builds):
            dirs[tag],sdk[tag],modules=get_sdk(build.resolve(strict=True),
                                                 baseline=players[tag] if tag=="A" else None)
            if adapter_builds:
                sdk[tag]["adapter"]=sdk[tag].pop("provider")
            players[tag].update(modules)
    check_components(players,sdk)
    path.mkdir(parents=True,exist_ok=False)
    for tag,exe in (("A",base),("C",candidate or base)):
        copy_checked(exe,path/"players"/(tag+".exe"),players[tag][exe.name])
        if sdk:
            for name,sha in components(players[tag],sdk).items():
                copy_checked(dirs[tag]/name,path/"players"/tag/name,sha)
    for name,digest in players["A"].items():
        if name!=base.name and not (sdk and name in varied(sdk)):
            copy_checked(base.parent/name,path/"bin"/name,digest)
    for name,digest in plan["inputs"].items():
        copy_checked(frozen/name,path/name,digest)
    return players,sdk


def launch_path(path,data,tag):
    folder=path/"bin"
    if data.get("deployment")=="installed":
        # A and B share the very same files. Reverse rounds also exchange
        # the installation directories to separate player cost from path cost.
        slot=int((tag=="C") != data["args"]["reverse"])
        folder=folder/str(slot)
    return folder/"studio.exe"


def expected_files(data,tag):
    files=dict(data["players"][tag])
    files["studio.exe"]=files.pop(next(k for k in files if k.endswith(".exe")))
    return files


def changes(path,data,tag):
    src="C" if tag=="C" else "A"
    package={"studio.exe":path/"players"/(src+".exe")}
    if data.get("physx"):
        package.update({name:path/"players"/src/name for name in varied(data["physx"])})
    return package


def installed(path,data,*,prepare=False):
    require(data.get("deployment")=="installed","Missing installation layout")
    for tag in "AC":
        exe=launch_path(path,data,tag)
        expected=expected_files(data,tag)
        if prepare:
            exe.parent.mkdir(exist_ok=False)
            package=changes(path,data,tag)
            for name,digest in expected.items():
                copy_checked(package.get(name,path/"bin"/name),exe.parent/name,digest)
        require(player(exe)==expected,f"Changed installed package {tag}")


def activate(path,data,case,tag,plan):
    cfg=plan["cases"][case]
    exe=launch_path(path,data,tag)
    if data.get("deployment")!="installed":
        for name,file in changes(path,data,tag).items():
            dst=exe.parent/name
            temp=dst.with_suffix(dst.suffix+".pending")
            shutil.copyfile(file,temp)
            temp.replace(dst)
    require(player(exe)==expected_files(data,tag),f"Changed player for {case}-{tag}")
    source=path/"active.ir.json"
    digest=data["caseSources"][case]
    copy_checked(path/cfg["path"],source,digest)
    return exe,source,digest


def check_staged(path,bins,sdk,casebook):
    """Read back immutable artifacts, never use whichever files ran last."""
    check_components(bins,sdk)
    for tag in "AC":
        require(loads.sha(path/"players"/(tag+".exe"))==executable(bins[tag]),
                "Player changed since capture")
        if sdk:
            require(all(loads.sha(path/"players"/tag/k)==v for k,v in components(bins[tag],sdk).items()),
                    "Staged PhysX library changed")
    for k,h in bins["A"].items():
        if k.endswith(".exe") or sdk and k in varied(sdk):
            continue
        require(re.fullmatch(r"(?:[a-zA-Z0-9_.-]+\.dll|spv/(?:[a-zA-Z0-9_.-]+\.spv|templates\.json|\.studio/renderer/[a-f0-9]{64}\.spv))",k) and
                ".." not in k and loads.sha(path/"bin"/k)==h, "Runtime data changed")
    require(all(loads.sha(path/k)==v for k,v in casebook["inputs"].items()),
            "Workload changed since capture")


def add_arguments(parser):
    parser.add_argument("--reference",type=Path,required=True)
    change=parser.add_mutually_exclusive_group(required=True)
    change.add_argument("--candidate",type=Path)
    change.add_argument("--physx-builds",nargs=2,type=Path,metavar=("OLD_BUILD","NEW_BUILD"),
                        help="Hold the player fixed and compare two SDK build directories containing parity.txt")
    change.add_argument("--provider-transition",nargs=2,type=Path,metavar=("OLD","NEW"),
                        help="Compare locked SDKs plus their required studio_physx.dll adapters")
    change.add_argument("--adapter-builds",nargs=2,type=Path,metavar=("OLD","NEW"),
                        help="Vary studio_physx.dll alone under the same pinned SDK and player")
    parser.add_argument("--out",type=Path,required=True)
    parser.add_argument("--frozen",type=Path,required=True)


def table(path, minimum):
    with path.open(encoding="utf-8-sig", newline="") as f:
        reader = csv.DictReader(f)
        columns = reader.fieldnames or []
        rows = list(reader)
    require(len(set(columns)) == len(columns) and len(rows) >= minimum and
            all(None not in r and None not in r.values() for r in rows), f"Incomplete {path}")
    return rows


def image_digest(path, width, height):
    with path.open("rb") as f:
        header = f.read(24)
    require(len(header) == 24 and header[:16] == b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR" and
            struct.unpack(">II",header[16:24]) == (width,height), f"Wrong stereo layer extent in {path}")
    return loads.sha(path)


def witness(folder, cfg, frames, size, *, every=1):
    metrics = table(folder / "frame.csv", frames)
    actors = table(folder / "actors.csv", frames)
    views = table(folder / "views.csv", frames)
    require(len(metrics) == len(views) == frames and len(actors) == frames*cfg["roles"],
            f"Frame or actor count changed in {folder}")
    width,height = map(int, size.split("x"))
    roles = cfg["roles"]
    for i, (row, view) in enumerate(zip(metrics, views)):
        group = actors[i*roles:(i+1)*roles]
        require(len({r["name"] for r in group}) == roles and
                all(int(r["frame"]) == i and r["tick"] == row["tick"] for r in group),
                f"Incomplete actor poses at {i}")
        require(int(view["width"]) == width and int(view["height"]) == height, f"Wrong view size at {i}")
        require(int(row["frame"]) == int(view["frame"]) == i and row["presented"] == "1" and
                int(row["version"]) == int(view["version"]) == ((1 << 40) | i) and
                row["tick"] == view["tick"] and int(row["actors"]) == cfg["roles"],
                f"Clock, view, or version mismatch at {i}")
    # Same fixed transport including display_s. Exclude only wall times.
    states = [{k:v for k,v in r.items() if not k.endswith("_ms") and k != "frame_start_ns"}
              for r in metrics]
    expected = {f"f{i:06d}{suffix}.png" for i in range(0, frames, every) for suffix in ("", "-right")}
    images = {p.name:image_digest(p,width,height) for p in sorted((folder / "eyes").glob("*.png"))}
    require(images.keys() == expected and
            all(images[f"f{i:06d}.png"] != images[f"f{i:06d}-right.png"] for i in range(0, frames, every)),
            "Missing or identical stereo layers")
    return dict(frames=frames, fields=len(states[0]), rows=len(actors),
                states=signature(states), actors=signature(actors), views=signature(views),
                events=loads.sha(folder / "events.jsonl"), images=images)


def proof_command(folder,settings,cfg):
    exe=folder.parent/"bin"/"studio.exe"
    source=folder.parent/"active.ir.json"
    return [str(exe), "--program", str(source), "--headless", "--validate",
               "--size", settings["size"], "--fps", str(settings["fps"]), "--rate", str(settings["rate"]),
               "--workers", "0", "--frames", "18", "--warmup", "4", "--prewarm", "--prewarm-frames",
               "--no-capture", *cfg["flags"], "--metrics", str(folder / "frame.csv"),
               "--actors", str(folder / "actors.csv"), "--views", str(folder / "views.csv"),
               "--events", str(folder / "events.jsonl"), "--sequence", str(folder / "eyes")]


def replay_stereo(folder,settings,cfg,*,frames=18,every=1):
    output=(folder/"output.log").read_text(encoding="utf8",errors="replace")
    require("validation=1" in output and "Vulkan errors=0 warnings=0" in output
            and "dropped_events=0" in output and f"raster_samples={cfg['samples']} " in output and
            f"extent={settings['size']}x2 shadow=2048 rate={settings['rate']}" in output,
            f"{folder.name} failed or changed quality. See {folder/'output.log'}")
    return witness(folder,cfg,frames,settings["size"],every=every)


def check_stereo(proof,bins,sdk,cases,plan):
    report=loads.read(proof)
    require(report["exclude_from_trends"] is True and report["workload"]==loads.identity(plan)
            and report["players"]==bins and report.get("physx")==sdk,"Wrong programs in stereo proof")
    require(set(cases)<=report["checks"].keys()<=plan["cases"].keys() and
            set(report["caseSources"])==set(report["checks"]),"Missing or extra replay checks")
    check_staged(proof.parent,bins,sdk,plan)
    runs={r["name"]:r for r in report["runs"]}
    require(len(runs)==len(report["runs"])==2*len(report["checks"]),"Duplicate or missing replays")
    for name,value in report["checks"].items():
        cfg=plan["cases"][name]
        require(report["caseSources"][name]==plan["inputs"][cfg["path"]],"Different input in stereo check")
        for tag in "AC":
            folder=proof.parent/f"{name}-{tag}"
            row=runs[folder.name]
            require(row["command"]==proof_command(folder,plan["settings"],cfg) and
                    row["log"]==loads.sha(folder/"output.log"),"Changed stereo launch or program log")
            require(replay_stereo(folder,plan["settings"],cfg)==value,"Changed stereo replay evidence")
    return loads.sha(proof)
