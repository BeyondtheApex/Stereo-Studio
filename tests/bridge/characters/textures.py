"""Check streamed mip chains on the same cast, solver, typed ECS columns and stereo render entry."""
import copy
import json
from pathlib import Path
import struct
import sys

from reload import exchange, publish

here = Path(__file__).resolve().parent
engine = here.parents[2]


def fixture(project):
    def page(name, extent, levels, pixel, first=None):
        w, h = extent
        data = b"".join((first if first and not i else pixel)*max(1, w >> i)*max(1, h >> i)
                        for i in range(levels))
        (project/(name+".pixels")).write_bytes(data)
        return len(data)
    # Two independently named sources have identical content. The schedule
    # must change indices without uploading a second copy.
    warm = bytes((192, 80, 40, 255))
    base = page("fabric.warm", (256, 128), 9, warm)
    page("fabric.alias", (256, 128), 9, warm)
    # Only the lower-resolution mips change. A broken view or a level-zero
    # sampling fallback would keep the reference material unchanged.
    page("fabric.cool", (256, 128), 9, bytes((15, 185, 192, 255)), first=warm)
    normal = page("flat", (32, 32), 6, bytes((128, 128, 255, 255)))
    page("weave", (32, 32), 6, bytes((224, 144, 224, 255)))
    glaze = page("indigo", (8, 4), 4, struct.pack("<4e", .125, .375, .75, 1))
    page("ochre", (8, 4), 4, struct.pack("<4e", 1.375, .25, .125, 1))
    return base, normal, glaze


def sources(log):
    line, = [s for s in log.splitlines() if s.startswith("renderer_inputs ")]
    return {key: int(n) for key, n in (s.split("=", 1) for s in line.split()[1:]) if key.startswith("image_")}


def compare(before, after, owner, attachment):
    old, new = [(folder/attachment).read_bytes() for folder in (before, after)]
    ids = (after/"id.bin").read_bytes()
    pixels = 480*200
    assert len(old) == len(new) == 2*pixels*8 and len(ids) == 2*pixels*4
    changed = [0, 0]
    for index, (key,) in enumerate(struct.iter_unpack("<I", ids)):
        sl = slice(8*index, 8*index+8)
        if old[sl] != new[sl]:
            assert key == owner, (attachment, index, owner, key)
            changed[index//pixels] += 1
    assert min(changed) > 100, (attachment, owner, changed)
    return changed


def streamed(args, root, project, report, run, checked, snapshot):
    tool = [args.node, engine/"authoring/build.mjs"]
    program, path = project/"Streamed.ir.json", project/"stream.bindings.json"
    run(*tool, "--renderer", here/"Streamed.ts", "--shaders", here/"shaders.json", "--out", program, cwd=project)
    run(*tool, "--bindings", here/"StreamBindings.ts", "--out", path, cwd=project)
    base, normal, glaze = fixture(project)
    total = base+normal+glaze
    spec = json.loads(path.read_bytes())
    graph = json.loads(program.read_bytes())
    cold = [args.player, "--headless", "--program", program, "--frames", "1", "--bindings"]
    cases = []
    for values, reason in ((dict(port="poses"), "single-sample image"),
                           (dict(samples=[dict(t=1, file="flat.pixels")]), "Missing initial image"),
                           (dict(samples=[dict(t=0, file="flat.pixels")]), "Wrong packed texture size"),
                           (dict(samples=[dict(t=0, file=str(project/"flat.pixels"))]), "relative to the bindings")):
        invalid = copy.deepcopy(spec)
        invalid["images"][0].update(values)
        cases.append((invalid, reason))
    invalid = copy.deepcopy(spec)
    invalid["images"][0]["samples"][1]["t"] = 0
    cases.append((invalid, "Unordered texture samples"))
    for i, (invalid, reason) in enumerate(cases):
        bad = project/f"texture-error-{i}.json"
        publish(bad, invalid)
        run(*cold, bad, cwd=root, reject=reason)
    protected = project/"ochre.pixels"
    before = protected.read_bytes()
    run(*cold, path, "--metrics", protected, cwd=root, reject="aliases a bound input")
    assert protected.read_bytes() == before

    def render(name, document, settings, frames, start):
        folder = root/name
        metrics = root/(name+".csv")
        log = run(args.player, "--headless", "--program", document, "--bindings", settings, "--profile",
                  "--fps", "8", "--time", str(start), "--frames", str(frames), "--validate",
                  "--metrics", metrics, "--readback", folder, cwd=root)
        checked(log, metrics, frames, 1, 9, 32071552)
        return folder, sources(log)

    outputs, costs = [], []
    for frame, expected in enumerate((total, total, total+base, total+base+normal, total*2)):
        folder, count = render("texture-"+str(frame), program, path, frame+1, 1.25)
        publications = 3+max(frame-1, 0)
        assert count["image_ports"] == 3 and count["image_source_bytes"] == total*2, count
        assert count["image_publications"] == publications and count["image_submissions"] == publications-2, count
        assert count["image_hits"] == (frame+1)*3-publications and count["image_uploaded_bytes"] == expected, count
        assert 0 < count["image_allocated_bytes"] <= count["image_resident_peak"], count
        outputs.append(folder)
        costs.append(count)

    digest = [snapshot(folder) for folder in outputs]
    assert digest[0] == digest[1] and len(digest[0]) == 7
    for filename in ("vertices.bin", "instances.bin", "id.bin", "depth.bin", "shadow.bin"):
        assert len({d[filename] for d in digest}) == 1, filename
    assert digest[0]["normal.bin"] == digest[2]["normal.bin"]
    assert digest[3]["normal.bin"] == digest[4]["normal.bin"]
    colors = [compare(outputs[i], outputs[i+1], owner, "color.bin") for i, owner in enumerate((102, 102, 103), 1)]
    normals = compare(outputs[2], outputs[3], 102, "normal.bin")

    # Gather the actual project dependencies, preserve their relative paths,
    # and re-open the collected files from a different working directory.
    sys.path.insert(0, str(engine/"tools"))
    from launcher import freeze
    request = {"options": {"--bindings": {"project": path.name}}}
    moved = root/"moved"
    sink = freeze.bundle.Sink(moved)
    freeze.gather_bindings(sink, request, root/"launch.json", project)
    freeze.gather_renderer(sink, graph, project)
    relocated = sink.add("authoring/"+program.name, program)
    settings = moved/request["options"]["--bindings"]["project"]
    final, count = render("moved-results", relocated, settings, 1, 1.75)
    assert snapshot(final) == digest[-1]
    assert count["image_publications"] == 3 and count["image_uploaded_bytes"] == total
    for item in project.glob("*.pixels"):
        assert item.read_bytes() == (settings.parent/item.name).read_bytes()

    # Holding a single set of pages, reject a short replacement and then
    # admit a complete new sRGB chain. Neither edit changes a pipeline.
    for entry in spec["images"]:
        entry["samples"] = entry["samples"][:1]
    for output in graph["pipelines"][0]["graph"]["outputs"]:
        output["readback"] = output["name"] == "color"
    publish(program, graph)
    publish(path, spec)
    live = project/"fabric.warm.pixels"
    changes = [(live, b"short", "rejected", None),
               (live, (project/"fabric.cool.pixels").read_bytes(), "installed", 5)]
    out = root/"watch-texture"
    metrics = root/"watch-texture.csv"
    frames = 1280
    command = [args.player, "--headless", "--program", program, "--bindings", path, "--validate", "--watch",
               "--profile", "--time", "1.25", "--fps", "120", "--frames", str(frames),
               "--metrics", metrics, "--readback", out]
    events, counters, rows = exchange(root, command, changes, metrics, frames, 150)
    assert (out/"color.bin").read_bytes() == (outputs[2]/"color.bin").read_bytes()
    assert not any(int(row["pipeline_hits"]) for row in rows[1:])
    assert int(counters["image_submissions"]) == 2 and int(counters["image_publications"]) == 4, counters
    assert int(counters["image_uploaded_bytes"]) == total+base and int(counters["image_hits"]) == 3*frames-4, counters
    assert int(counters["image_resident_peak"]) > int(counters["image_allocated_bytes"]), counters
    report["images"] = dict(cold_rejections=len(cases)+1, costs=costs, colors=colors, normals=normals,
                            final=digest[-1], moved=count, reload=dict(events=events, counters=counters))
