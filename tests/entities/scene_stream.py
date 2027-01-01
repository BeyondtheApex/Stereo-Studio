"""A/A/B asset replay across the frozen scene-package migration."""
import argparse
from collections import Counter
from copy import deepcopy
import itertools
from pathlib import Path
from statistics import median
import sys

import stream_scale as scale
import owner_control
from asset_reload import ROOT, watch, copy_cast, check_asset_tasks
from stream_pages import trace
from stream_scale import w, calls, compact_environment, runtime, write

sys.path.insert(0, str(ROOT / "tools/performance"))
import scene_modules
import scene_replay
import players


def envelope(base, candidate, archive, current, same_package=False):
    a = scene_replay.workload(archive, not same_package)
    c = scene_replay.workload(current, False)
    before, after = players.player(base), players.player(candidate)
    matched = scene_replay.library_control(before, after)
    if same_package:
        w.require(a == c and before == {**after, "studio.exe":before["studio.exe"]},
                  "Single-variable comparison changed inputs or runtime files")
        materials = {k:entry["ir"] for k,entry in c["cases"].items()}
        stages = {k:v for k,v in before.items() if k.startswith("spv/")}
        w.require(stages, "Missing installed shader files")
    else:
        materials = scene_replay.workload_control(archive, current, a, c)
        stages = scene_modules.library(base.parent / "spv", candidate.parent / "spv")
    programs = {k: dict(base=w.sha(archive / a["cases"][k]["path"]),
                        candidate=w.sha(current / c["cases"][k]["path"])) for k, _ in scale.CASES}
    return dict(inputs=dict(base=w.identity(a), candidate=w.identity(c)), programs=programs,
                stages=stages, materials=materials, binaries={
                    key: dict(exe=players.executable(files), files=files) for key, files in
                    (("base", before), ("candidate", matched), ("installed", after))})


def targets(root):
    return {k: (root / k / "bin/studio.exe", root / k / "source") for k in ("base", "candidate", "installed")}


def validate(verified, proof):
    paths = targets(verified)
    w.require(not proof.get("samePackage") or not proof.get("actorFirst"), "Mixed comparison policies")
    for case, _ in scale.CASES:
        ordered = isinstance(proof["work"][case]["cold"]["buffer_submits"], dict)
        w.require(ordered == proof.get("actorFirst", False), "Changed startup batch policy")
    rows = scale.inspect(verified, proof)
    expected = [(0, case, role) for case, _ in scale.CASES for role in paths]
    w.require([(r["turn"],r["case"],r["role"]) for r in rows] == expected,
              "Incomplete validation or wrong process order")
    for name, (exe, _) in paths.items():
        w.require(players.player(exe) == proof["binaries"][name]["files"], "Installed files changed")
    base, old = paths["base"]
    actual, current = paths["installed"]
    info = envelope(base, actual, old, current, proof.get("samePackage",False))
    w.require(all(proof[k] == v for k, v in info.items()), "Shader proof or installation changed")
    w.require(w.identity(w.validate(paths["candidate"][1])) == proof["inputs"]["candidate"],
              "Control input drift")
    return paths


def controls(verified, proof):
    # Exercise the same admission code against private copies of the proof.
    results = {}
    for fault in ("wrong-program", "omitted-run", "changed-library", "shader-proof", "wrong-batches",
                  "wrong-package"):
        invalid = deepcopy(proof)
        if fault == "wrong-program":
            invalid["programs"]["cast"]["candidate"] = "0"*64
        elif fault == "omitted-run":
            invalid["runs"].pop()
        elif fault == "changed-library":
            invalid["binaries"]["candidate"]["files"][scene_replay.SOLVER] = "0"*64
        elif fault == "wrong-batches":
            invalid["actorFirst"] = not proof.get("actorFirst", False)
        elif fault == "wrong-package":
            invalid["samePackage"] = not proof.get("samePackage", False)
        else:
            invalid["stages"] = {}
        try:
            validate(verified, invalid)
        except ValueError as e:
            results[fault] = str(e)
        else:
            raise ValueError(f"Accepted invalid transition: {fault}")
    write(verified / "rejections.json", results)


def install(args, out):
    base, candidate, old, current = (name.resolve(strict=True)
                                    for name in (args.base, args.candidate, args.archive, args.inputs))
    proof = envelope(base, candidate, old, current, args.same_package)
    if args.same_package:
        proof["samePackage"] = True
    if args.actor_first:
        proof["actorFirst"] = True
    for key in ("base", "candidate", "installed"):
        exe, source = (base, old) if key == "base" else (candidate, current)
        files = proof["binaries"][key]["files"]
        scene_replay.install(out / key, exe, source, w.validate(source), files, base.parent if key == "candidate" else None)
    proof.update(kind="asset-transition", exclude_from_trends=True, rounds=6, work={}, routes={}, runs=[])
    return proof, targets(out)


def activation(root, workload, players_, data, turn, case, n, role, kind):
    key = "base" if role == "repeat" else role
    exe, directory = players_[key]
    dest = root / (f"{case}-{turn:02}-{role}" if turn >= 0 else f"warmup-{case}-{role}")
    api = root / "dump" / dest.name if kind == "api" else None
    work, row = scale.run_case(exe, directory, workload[key], dest, case, n,
                               kind == "verify", True, api, data["programs"][case],
                               actor_log=data["kind"] != "asset-owner-control", edit_delay_ms=data.get("editDelayMs", 0),
                               ordered_side=key if data.get("actorFirst") else None)
    if data.get("editDelayMs"):
        w.require(row["cuts"][0] >= 150, "First edit still in the startup interval")
    side = "base" if key == "base" else "candidate"
    if key != "base" and data["kind"] == "asset-owner-control":
        w.require(all(edit.get("reused_document") == "1" for edit in row["activations"]),
                  "Owner control did not reuse the unchanged document")
    w.require(row["files"]["program.ir.json"] == data["programs"][case][side], "Wrong scene side")
    expected = data["work"].setdefault(case, work)
    w.require(expected == work, f"Different {case} inputs or results {[k for k in work if expected.get(k) != work[k]]}")
    route = {k: row["samples"][k] for k in scale.ROUTE}
    w.require(data["routes"].setdefault(case, route) == route, "Different transfer costs")
    if api is not None:
        data["api"].setdefault(case, {})[key] = dict(calls(api))
    data["runs" if turn >= 0 else "warmups"].append(dict(turn=turn, case=case, role=role,
         directory=dest.name, digest=w.sha(dest / "result.json")))
    print(case, turn, role, row["cuts"], row["host"]["peak_commit_bytes"], flush=True)


def api_checks(data):
    keys = ("vkCmdDraw", "vkCmdDrawIndexed", "vkCmdDispatch", "vkCmdCopyBufferToImage",
            "vkCmdCopyImageToBuffer", "vkCmdCopyBuffer", "vkQueueSubmit2", "vkWaitSemaphores")
    for case, _ in scale.CASES:
        a, c = (Counter(data["api"][case][k]) for k in ("base", "candidate"))
        savings = {"vkQueueSubmit2", "vkWaitSemaphores"} if data.get("actorFirst") else set()
        if data.get("samePackage"):
            w.require(a == c, f"Changed {case} device traffic in CPU-only comparison")
        changed = {k: (a[k], c[k]) for k in keys if a[k] - c[k] != int(k in savings)}
        w.require(not changed, f"Changed {case} API counts {changed}")
        if savings or data.get("samePackage"):
            w.require(all(0 < counts["vkAllocateMemory"] == counts["vkFreeMemory"] for counts in (a, c))
                      and c["vkAllocateMemory"] <= a["vkAllocateMemory"]
                      and 0 < c["vkMapMemory"] <= a["vkMapMemory"],
                      f"Unexpected {case} memory ownership or mapping count")


def resize(out, programs, workload, data, *, measure=False, workers=4, dump=None):
    # Swap the entire cast topology in flight. Verify that every frame
    # belongs to the correct population, that no geometry is silently
    # dropped on shrinking and that the final stereo image was recreated.
    observations = {}
    for key, (player, inputs) in programs.items():
        folder = out / key
        folder.mkdir()
        sizes = ("cast", "cast-16", "cast", "cast-16")
        plan = workload[key]
        installed = {name: copy_cast(inputs, plan, folder, name).read_bytes() for name in set(sizes)}
        program = folder / "program.ir.json"
        program.write_bytes(installed[sizes[0]])
        edits = [(program, installed[name], None) for name in sizes[1:]]
        frames, actors = folder / "frames.csv", folder / "actors.csv"
        header = ["--watch", "--headless", "--paused", "--no-capture", "--parallel-frame"]
        if not measure:
            header.append("--validate")
        count = 1024
        args = [str(player), "--program", str(program), *header, "--frames", str(count), "--size", "1920x1080",
                "--shadow", "1024", "--fps", "90", "--rate", "120", "--workers", str(workers),
                "--metrics", str(frames), "--actors", str(actors), "--shot", str(folder / "active.png")]
        host = {}
        def capture(proc):
            host.update(scale.HostCapture(proc).result())
        env = runtime("time" if measure else "verify")
        if dump:
            env = compact_environment(dump, env)
            env["STUDIO_SUBMISSION_TRACE"] = "1"
        text, reports = watch(args, folder, edits, preserve_metadata=False, timeout=180, finished=capture, env=env)
        check_asset_tasks(text)
        cuts = [0] + [int(x["frame"]) for x in reports]
        w.require(len(cuts) == len(sizes) and cuts == sorted(set(cuts)) and cuts[-1] < count - 1,
                  "Lost a cast replacement")
        population = Counter(int(row["frame"]) for row in scale.read_csv(actors))
        rows = list(scale.read_csv(frames))
        w.require(len(rows) == len(population) == count, "Lost frames or actors")
        for i, row in enumerate(rows):
            epoch = sum(frame <= i for frame in cuts)
            roles = plan["cases"][sizes[epoch-1]]["roles"]
            w.require(population[i] == roles and int(row["draws"]) == 3 + 2*roles and
                      int(row["version"]) == (epoch << 40 | i) and row["presented"] == "1" and row["tick"] == "0",
                      f"Partial installation at {i} in {key}")
        shots = [w.sha(folder / name) for name in ("active.png", "active-right.png")]
        w.require(program.read_bytes() == installed[sizes[-1]] and shots == data["work"][sizes[-1]]["eyes"],
                  "Reloaded cast differs from a fresh 16-person install")
        versions = [dict(p.split("=") for p in s.split()) for s in text.splitlines() if s.startswith("asset_load_ms=")]
        w.require(len(versions) == len(sizes), "Changed asset installation count")
        for before, after in zip(versions, versions[1:]):
            w.require(int(after["frame_allocations"]) == 9 and int(after["frame_reused"]) == 0 and
                      after["frame_new_bytes"] != before["frame_new_bytes"], "Stale per-frame data after resizing")
        releases = [dict(p.split("=") for p in s.split()) for s in text.splitlines() if s.startswith("asset_release=")]
        if "frame_reserved" in versions[0]:
            reserved = 3 if workers else 0
            w.require([int(v["frame_reserved"]) for v in versions] == [0] + 3*[reserved],
                      "Missing or unexpected preallocated frame pages")
            expected = [int(r["reload"]) for r in reports] if workers else []
            w.require([int(v["asset_release"]) for v in releases] == expected,
                      "Lost or duplicated frame retirement")
            for prior, current, released in zip(versions, versions[1:], releases):
                w.require(0 < int(released["released_bytes"]) <= int(prior["frame_new_bytes"])
                          and int(current["frame_peak_bytes"]) == int(prior["frame_new_bytes"]) +
                              int(current["frame_new_bytes"]), "Wrong page generation")
                if "frame_retained" in current:
                    w.require(0 < int(current["frame_retained"]) <= 3 and int(current["skin_point"]) > 0
                              and float(current["drain_ms"]) == float(current["buffer_immediate_ms"]) == 0
                              and int(released["released_bytes"]) == int(prior["frame_new_bytes"]),
                              "Changed topology lost its submitted reader or freed the wrong frame page")
            if not workers:
                w.require(all(int(row.get("frame_retained", 0)) == 0 for row in versions),
                          "Synchronous reload retained an unowned slot")
        observations[key] = dict(cuts=cuts, sizes=sizes, shots=shots, versions=versions, reports=reports,
             host=host, releases=releases, workers=workers, validation=not measure,
             files={p.name: w.sha(p) for p in (frames, actors, program, folder / "playback.log")})
        print(key, cuts, [int(v["frame_new_bytes"]) for v in versions], flush=True)
        write(out / "resize.json", observations)
    return observations


def page_check(out, programs, workload, data):
    # Detailed API dumps remain separate from timing and the compact
    # submission census. Count live Vulkan allocations, including mappings.
    from transfer_cost import sample
    pages = {}
    for key in ("base", "candidate"):
        exe, inputs = programs[key]
        folder = out / (key + "-api")
        env = compact_environment(folder, runtime("time"))
        settings = folder / "vk_layer_settings.txt"
        settings.write_text(settings.read_text().replace("detailed = false", "detailed = true"))
        env["VK_APIDUMP_DETAILED"] = "TRUE"
        identity, obs = sample(exe, inputs, workload[key], out / key, case="cast-16", frame_count=1024,
                               size="1920x1080", shadow=1024, env=env, timeout=180)
        expect = data["work"]["cast-16"]
        w.require(identity.pop("program") == expect["programs"][key] and
                  all(expect[k] == v for k, v in identity.items() if k != "device") and
                  identity["device"].replace(" validation=0", "") == expect["device"],
                  "Changed page workload")
        report = trace(folder / "api.txt")
        report.update(files=obs["files"], shots=identity["eyes"], binary=data["binaries"][key]["exe"])
        pages[key] = report
        write(out / "pages.json", pages)
        print(key, report["allocations"], report["peak"], flush=True)
    compare_pages(pages)


def compare_pages(pages):
    old, new = pages["base"], pages["candidate"]
    w.require(new["allocations"] <= old["allocations"] and
              all(new["peak"][k] <= v for k,v in old["peak"].items()), "More device memory or mapped pages")
    w.require(set(new["frames"]) == set(old["frames"]) == {"0", "1023"} and
              all(new["frames"][i][k] <= limit for i, row in old["frames"].items() for k, limit in row.items()),
              "Startup pages remained live during playback")


def verify_envelope(index):
    # Verify each individual proof, including the role-specific file. A
    # warmer process must not silently replace a failed official sample.
    proof = Path(index["verified"])
    w.require(w.sha(proof / "verification.json") == index["verification"], "Changed verification")
    checked = w.read(proof / "verification.json")
    validate(proof, checked)
    if index["kind"]=="asset-owner-control":
        owner_control.without_actor_log(checked)
        checked.update(verified=str(proof),verification=index["verification"])
        w.require(owner_control.verify(Path(index["owner"]),checked)==index["ownerDigest"],"Owner proof changed")
    w.require(all(index[k] == v for k,v in checked.items() if k != "runs"), "Changed workload envelope")


def recompute(out):
    index = w.read(out / "measurements.json")
    verify_envelope(index)
    scale.summarize(out)
    groups = scale.inspect(out, index)
    report = {}
    for case, length in scale.CASES:
        runs = {(row["turn"], row["role"]): row for row in groups if row["case"] == case}
        samples = {}
        for key, row in runs.items():
            metrics = row["samples"]
            costs = {k: median(metrics[k]) for k in ("commit_ms", "stage_ms", "decode_ms", "frame_ms",
                    "asset_load_ms", "wait_ms", "reload_ms", "read_ms", "gpu_ms")}
            costs["other_commit_ms"] = median(m-a for m,a in zip(metrics["commit_ms"],
                                                               metrics["asset_load_ms"],strict=True))
            interval = row["interval"]
            cycles = int(interval["process_cycles"]) / length / 1e6
            main = int(interval["main_cycles"]) / length / 1e6
            costs.update(cycles=cycles, owner=main, other=cycles-main)
            samples[key] = costs
        comparisons = report[case] = {}
        for name in samples[0, "base"]:
            pairs = [[samples[i, role][name] for role in ("base", "repeat", "candidate")]
                     for i in range(index["rounds"])]
            a = [z-x for x,_,z in pairs]
            b = [z-y for _,y,z in pairs]
            noise = [abs(x-y) for x,y,_ in pairs]
            comparisons[name] = dict(base=median(x for x,_,_ in pairs), repeat=median(y for _,y,_ in pairs),
                candidate=median(z for _,_,z in pairs), control=median(noise), controlMax=max(noise),
                delta=median(a), twin=median(b), before=median(z-x for i,(x,y,z) in enumerate(pairs)
                    if list(scale.ORDERS[i]).index("candidate") < list(scale.ORDERS[i]).index("base")),
                after=median(z-x for i,(x,y,z) in enumerate(pairs)
                    if list(scale.ORDERS[i]).index("candidate") > list(scale.ORDERS[i]).index("base")),
                bothSlower=sum(z>max(x,y) for x,y,z in pairs),
                bothFaster=sum(z<min(x,y) for x,y,z in pairs), runs=pairs)
    return report


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ("out", "base", "candidate", "archive", "inputs", "verified"):
        p.add_argument("--" + name, type=Path, required=name == "out")
    action = p.add_mutually_exclusive_group()
    for mode in ("api", "measure", "resize", "pages", "summarize"):
        action.add_argument("--" + mode, action="store_true")
    action.add_argument("--check-envelope", choices=("measurements", "recheck"),
                        help="Revalidate the original workload and all control files for a timing run")
    action.add_argument("--recheck", choices=[name for name,_ in scale.CASES],
                        help="Isolated A/A/B repeat of one case, excluded from the full gate")
    p.add_argument("--owner-control",type=Path,help="Verified comparison without actor CSV formatting")
    p.add_argument("--actor-first", action="store_true",
                   help="Require exactly three vs two geometry batches at startup for both cast sizes")
    p.add_argument("--same-package", action="store_true",
                   help="Keep inputs, DLLs, shaders and API counts fixed while comparing CPU changes")
    p.add_argument("--delay-first-edit", action="store_true",
                   help="Delay the first external edit 800 ms for a separate cast-16 diagnostic")
    args = p.parse_args()
    if args.actor_first and (args.verified or args.check_envelope or args.summarize):
        p.error("--actor-first only applies when creating a verification")
    if args.same_package:
        if args.archive or args.actor_first or args.verified or args.check_envelope or args.summarize:
            p.error("--same-package requires a new proof with a single --inputs directory")
        args.archive = args.inputs
    if args.owner_control and not (args.measure or args.recheck):
        p.error("--owner-control requires --measure or --recheck and an unmodified full verification")
    if args.delay_first_edit and args.recheck != "cast-16":
        p.error("--delay-first-edit requires --recheck cast-16 and cannot enter the main gate")
    out = args.out.resolve()
    if args.check_envelope:
        verify_envelope(w.read(out / (args.check_envelope + ".json")))
        return
    if args.summarize:
        write(out / "replay.json", recompute(out))
        return
    if args.api or args.measure or args.resize or args.pages or args.recheck:
        if not args.verified:
            p.error("Need --verified before API, resize, pages or timing")
    elif args.verified or not all((args.base, args.candidate, args.archive, args.inputs)):
        p.error("Verify with --base --candidate --archive --inputs")
    out.mkdir(parents=True)
    if args.verified:
        source = args.verified.resolve(strict=True)
        data = w.read(source / "verification.json")
        programs = validate(source, data)
        data.update(verified=str(source), verification=w.sha(source / "verification.json"), runs=[])
        if args.owner_control:
            owner_control.without_actor_log(data)
            owner=args.owner_control.resolve(strict=True)
            data.update(owner=str(owner),ownerDigest=owner_control.verify(owner,data))
    else:
        data, programs = install(args, out)
    workload = {k: w.validate(path) for k, (_, path) in programs.items()}
    if args.resize:
        resize(out, programs, workload, data)
        return
    if args.pages:
        page_check(out, programs, workload, data)
        return
    if args.measure or args.recheck:
        data.update(warmups=[])
        order = itertools.chain(scale.warmup(), scale.schedule(data["rounds"]))
        if args.recheck:
            data.update(recheck=args.recheck)
            if args.delay_first_edit:
                data.update(editDelayMs=800)
            order = (item for item in order if item[1] == args.recheck)
        kind = "measure"
    elif args.api:
        data.update(api={})
        order = ((0, case, n, side) for case, n in scale.CASES for side in ("base", "candidate"))
        kind = "api"
    else:
        order = ((0, case, n, side) for case, n in scale.CASES for side in programs)
        kind = "verify"
    for work in order:
        activation(out, workload, programs, data, *work, kind)
    for k, (exe, path) in programs.items():
        w.require(players.player(exe) == data["binaries"][k]["files"] and w.validate(path) == workload[k],
                  "Installed player or workload changed")
    if args.recheck:
        scale.inspect(out, data)
        scale.inspect(out, dict(data, runs=data["warmups"]))
        write(out / "recheck.json", data)
    elif args.measure:
        write(out / "measurements.json", data)
        scale.summarize(out)
    elif args.api:
        write(out / "api.json", data)
        api_checks(data)
    else:
        write(out / "verification.json", data)
        validate(out, data)
        controls(out, data)


if __name__ == "__main__":
    main()
