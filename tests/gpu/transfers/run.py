"""Transfer-only queue and Vulkan host copy controls on identical image traffic."""
import argparse
import json
from pathlib import Path
import re
import struct
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ENGINE = HERE.parents[2]
sys.path.insert(0, str(HERE.parent))
from paired import calls, compare, digest, dump, execute, quantiles, require, samples, schedule

sys.path.insert(0, str(ENGINE / "tests/capture"))
from readback import CASES as CAMERAS

ROUTES = ("shared", "transfer", "core", "ext")
FIELDS = ("frame_ms", "put_ms", "submit_ms", "wait_ms", "get_ms")


def asset(exe, out, name):
    manifest = json.loads((ENGINE / "tests/performance/workloads.json").read_text(encoding="utf8"))
    path = f"assets/characters/{name}.glb"
    model = ENGINE / path
    require(digest(model) == manifest["assets"][path], "Unexpected asset version", model)
    with model.open("rb") as stream:
        magic, version, total, size, kind = struct.unpack("<4s3I4s", stream.read(20))
        require(magic == b"glTF" and version == 2 and total == model.stat().st_size and kind == b"JSON", model)
        gltf = json.loads(stream.read(size))
        length, kind = struct.unpack("<I4s", stream.read(8))
        require(kind == b"BIN\0", kind)
        image, = [i for i in gltf["images"] if i["name"] == "rig_basecolor"]
        view = gltf["bufferViews"][image["bufferView"]]
        require(view["buffer"] == 0 and view["byteOffset"] + view["byteLength"] <= length, model)
        stream.seek(view["byteOffset"], 1)
        encoded = out / (name + ".jpg")
        encoded.write_bytes(stream.read(view["byteLength"]))
    rgba = out / (name + ".rgba")
    proc = subprocess.run([exe, "--decode", encoded, rgba], stdout=subprocess.PIPE, text=True, timeout=20)
    require(proc.returncode == 0, "Reconfigure with project stb codecs to run static uploads")
    width, height = map(int, proc.stdout.split())
    require(rgba.stat().st_size == width * height * 4, rgba)
    return dict(task="upload", width=width, height=height, asset=rgba.name, digest=digest(rgba))


def workloads(exe, out, full):
    result = {"small": dict(task="cycle", width=128, height=128),
              "stream": dict(task="upload", width=391, height=257)}
    for label, (width, height), _, _, _, _, depth in CAMERAS:
        if label == "dense" or (full and label == "regular"):
            # The isolated comparison packs the two HDR eyes and optional depth
            # into an equal-size RGBA8 stream. It does not time the encoder.
            result[label] = dict(task="read", width=width * 2, height=height * (3 if depth else 2))
    if full:
        del result["stream"]
        for name in ("studio", "companion"):
            result[name] = asset(exe, out, name)
    return result


def options(text, prefix):
    line, = (v for v in text.splitlines() if v.startswith(prefix + " "))
    return dict(token.split("=", 1) for token in line.split()[1:])


def check_api(actual, folder, route, data, n):
    direct = route in ("core", "ext")
    puts = data["sent"] // data["bytes"]
    gets = data["received"] // data["bytes"]
    barriers = n - puts + gets if direct else n + puts + 2 * gets + data["handoffs"]
    expected = dict(vkQueueSubmit2=data["submits"], vkWaitSemaphores=n, vkCmdDispatch=n,
                    vkCreateBuffer=0 if direct else 2, vkDestroyBuffer=0 if direct else 2,
                    vkCmdPipelineBarrier2=barriers, vkCmdCopyBufferToImage=0 if direct else puts,
                    vkCmdCopyImageToBuffer=0 if direct else gets)
    for name, number in (("vkCopyMemoryToImage", puts), ("vkCopyImageToMemory", gets),
                         ("vkTransitionImageLayout", 1)):
        expected[name] = number if route == "core" else 0
        expected[name + "EXT"] = number if route == "ext" else 0
    require(all(actual[k] == v for k, v in expected.items()), "Unexpected API trace", folder,
            {k: [v, actual[k]] for k, v in expected.items() if actual[k] != v})


def launch(exe, out, folder, route, case, kind, warm, count):
    task = case["task"]
    w, h = case["width"], case["height"]
    args = [exe, route, task, kind, folder, str(w), str(h), str(warm), str(count)]
    if "asset" in case:
        args.append(out / case["asset"])
    log = execute(args, folder, kind)
    if log is None:
        return None
    device, = (v for v in log.splitlines() if v.startswith("device="))
    direct = route in ("core", "ext")
    separate = route == "transfer"
    requested = route.removeprefix("without-")
    require("Vulkan=" + ("1.3" if requested == "ext" else "1.4") in device, "Incorrect API version", device)
    info = {"route": route, "device": re.sub(r" (validation|Vulkan)=[0-9.]+", "", device)}
    if route != requested:
        info["fallback"] = options(log, "fallback")
        require(info["fallback"] == dict(blocked=requested, actual="shared"), "Incorrect fallback", info)
    if direct:
        info["host"] = options(log, "host")
    if requested != "ext":
        info["features"] = {line.split()[1]: dict(word.split("=") for word in line.split()[2:])
                            for line in log.splitlines() if line.startswith("feature ")}
        require(len(info["features"]) == 21, "Missing Vulkan feature probes")
    data = {k: int(v) for k, v in options(log, "traffic").items()}
    n = warm + count
    size = w * h * 4
    puts = 1 if task == "read" else n
    gets = int(kind == "verify") if task == "upload" else n
    handoffs = 2 * n - int(task == "upload" and not gets) if separate else 0
    expected = dict(width=w, height=h, bytes=size, sent=size * puts, received=size * gets,
                    copies=0 if direct else puts + gets, handoffs=handoffs,
                    submits=n + (puts + gets if separate else 0), staging=0 if direct else 2 * size)
    require(all(data[k] == v for k, v in expected.items()) and (data["owner"] != data["graphics"]) == separate,
            "Transfer profile drift", data, expected)
    info["traffic"] = data
    rows = samples(folder, warm, count)
    for row in rows:
        i = int(row["index"]) + 1
        transfers = (1 if task == "read" else i) + (int(bool(gets) and i == n) if task == "upload" else i)
        require(row["point"] == i + (transfers if separate else 0), "Timeline drift", folder, row)
    if kind == "verify":
        require((folder / "pixels.bin").stat().st_size == size, "Wrong readback size")
        info["pixels"] = digest(folder / "pixels.bin")
    if kind == "api":
        actual = calls(folder)
        check_api(actual, folder, route, data, n)
        info["calls"] = dict(actual)
    if kind == "time":
        info["metrics"] = quantiles(rows, FIELDS)
        info["table"] = digest(folder / "samples.csv")
    return info


def cases(work):
    for name in work:
        yield f"{name}-transfer", "shared", "transfer"
        if work[name]["task"] != "read":
            yield f"{name}-core", "shared", "core"
        if name in ("small", "studio"):
            yield f"{name}-ext", "core", "ext"


def summarize(out):
    doc = json.loads((out / "measurements.json").read_text(encoding="utf8"))
    runs = doc["runs"]
    order = list(schedule(list(cases(doc["work"])), doc["pairs"]))
    require(len(order) == len(runs), "Invalid process count")
    for case, run in zip(order, runs):
        require(case == (run["case"], run["turn"], run["role"], run["route"]), "Mismatched schedule")
        folder = out / run["folder"]
        require(digest(folder / "samples.csv") == run["table"] and
                quantiles(samples(folder, doc["warmup"], doc["frames"]), FIELDS) == run["metrics"],
                "Samples changed", folder)
    result = dict(processes=len(runs), frames=len(runs) * doc["frames"], comparisons=compare(runs, FIELDS),
                  bounded={})
    for name, records in doc["bounded"].items():
        result["bounded"][name] = {}
        for route, record in records.items():
            folder = out / "bounded" / name / route
            require(digest(folder / "samples.csv") == record["table"], "Changed diagnostic samples")
            result["bounded"][name][route] = samples(folder, 1, 2)
    dump(out / "summary.json", result)
    for label, metrics in result["comparisons"].items():
        print(label, "P95", metrics["frame_ms_p95"])


def verified(exe, out, full):
    work = workloads(exe, out, full)
    doc = dict(binary=digest(exe), work=work, verify={}, api={})
    device = None
    for name, case in work.items():
        group = doc["verify"][name] = {}
        for route in ROUTES:
            r = launch(exe, out, out / "verify" / name / route, route, case, "verify", 0, 4)
            if not r:
                print("Unavailable", route)
                continue
            if not device:
                device = r["device"]
            require(device == r["device"], "Device changed")
            group[route] = r
        require("shared" in group and len({m["pixels"] for m in group.values()}) == 1,
                "Capture mismatch", name)
        print("Verified", name, case["task"], group["shared"]["traffic"]["bytes"], list(group), flush=True)
    dump(out / "verification.json", doc)
    if not all(len(v) == len(ROUTES) for v in doc["verify"].values()):
        sys.exit(77)
    if full:
        for name, case in work.items():
            group = doc["api"][name] = {}
            for route in ROUTES:
                r = launch(exe, out, out / "api" / name / route, route, case, "api", 0, 4)
                require(r and device == r["device"], "Unexpected API device")
                group[route] = r
            print("API", name, "submits", [r["traffic"]["submits"] for r in group.values()], flush=True)
        dump(out / "verification.json", doc)
    return doc


def reuse(exe, folder):
    doc = json.loads((folder / "verification.json").read_text(encoding="utf8"))
    require(doc["binary"] == digest(exe), "Binary changed since API verification")
    require(set(doc["work"]) == {"small", "dense", "regular", "studio", "companion"}, "Unexpected workloads")
    for name in doc["work"]:
        case = doc["work"][name]
        if "asset" in case:
            require(digest(folder / case["asset"]) == case["digest"], "Asset changed since verification")
        for route in ROUTES:
            require(digest(folder / "verify" / name / route / "pixels.bin") == doc["verify"][name][route]["pixels"]
                    and doc["verify"][name][route]["pixels"] == doc["verify"][name]["shared"]["pixels"],
                    "Verified pixels changed")
            api = folder / "api" / name / route
            measured = calls(api)
            require(measured == doc["api"][name][route]["calls"], "API records changed")
            check_api(measured, api, route, doc["api"][name][route]["traffic"], 4)
    return doc


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--exe", type=Path)
    p.add_argument("--verified", type=Path, help="Reuse a separate --api run of the identical binary")
    p.add_argument("--warmup", type=int, default=15)
    p.add_argument("--frames", type=int, default=45)
    p.add_argument("--pairs", type=int, default=6)
    mode = p.add_mutually_exclusive_group()
    mode.add_argument("--api", action="store_true")
    mode.add_argument("--measure", action="store_true")
    mode.add_argument("--summarize", action="store_true")
    a = p.parse_args()
    out = a.out.resolve()
    if a.summarize:
        summarize(out)
        return
    require(a.exe, "Missing --exe")
    exe = a.exe.resolve(strict=True)
    require(not a.measure or not out.exists() or not any(out.iterdir()), "Choose a fresh directory")
    out.mkdir(exist_ok=True, parents=True)
    require(not a.verified or a.measure, "--verified is valid with --measure only")
    source = a.verified.resolve() if a.verified else out
    doc = reuse(exe, source) if a.verified else verified(exe, out, a.measure or a.api)
    if not a.measure:
        return
    work = doc["work"]
    device = doc["verify"]["small"]["shared"]["device"]
    doc.update(pairs=a.pairs, frames=a.frames, warmup=a.warmup, runs=[], bounded={}, source=str(source))
    require(a.pairs > 0 and a.pairs % 6 == 0 and a.frames >= 20 and a.warmup > 0, "Invalid process counts")
    for i, (label, turn, role, route) in enumerate(schedule(list(cases(work)), a.pairs)):
        folder = out / "time" / f"{i:03}-{label}-{turn:02}-{role}"
        case = work[label.split("-")[0]]
        r = launch(exe, source, folder, route, case, "time", a.warmup, a.frames)
        require(r and device == r["device"], "Device changed")
        doc["runs"].append(dict(r, case=label, turn=turn, role=role, folder=str(folder.relative_to(out))))
        if i % 12 == 11:
            print("Measured", i + 1, "processes", flush=True)
    # The large host readbacks can take seconds per call. Record both raw
    # samples separately, without folding them into the balanced P95 study.
    for name in ("dense", "regular"):
        group = doc["bounded"][name] = {}
        for route in ("shared", "core"):
            r = launch(exe, source, out / "bounded" / name / route, route, work[name], "time", 1, 2)
            require(r and device == r["device"], "Device changed")
            group[route] = r
        print("Bounded read", name, flush=True)
    require(digest(exe) == doc["binary"] and all(digest(source / c["asset"]) == c["digest"]
            for c in work.values() if "asset" in c), "Changed executable or assets")
    dump(out / "measurements.json", doc)
    summarize(out)


if __name__ == "__main__":
    main()
