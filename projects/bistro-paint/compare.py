"""Verify matched Vulkan captures and make an offline comparison with the three references."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil

import project

CAMERAS = {"counter": "室内", "street": "街景", "terrace": "门面"}
LABELS = {"stock": "原版 Bistro", "reference": "参考图", "paint": "Bistro Paint · 实渲"}
GRID = (96, 54)


def lab(rgb):
    """IEC sRGB to CIELAB, 2-degree observer, D65. The input is 8-bit display RGB."""
    import numpy as np

    s = np.arange(256, dtype=np.float64) / 255
    linear = np.where(s <= .04045, s / 12.92, ((s + .055) / 1.055) ** 2.4)
    xyz = np.array([[.4124564, .3575761, .1804375],
                    [.2126729, .7151522, .0721750],
                    [.0193339, .1191920, .9503041]]) / np.array([.95047, 1, 1.08883])[:, None]
    t = linear[rgb] @ xyz.T
    d = 6 / 29
    x, y, z = np.moveaxis(np.where(t > d**3, np.cbrt(t), t / (3*d*d) + 4/29), -1, 0)
    return np.stack([116*y - 16, 500*(x - y), 200*(y - z)], axis=-1)


def measure(im):
    import numpy as np
    from PIL import Image

    # Calculate percentiles on the actual source pixels. The separate tile
    # metric deliberately downweights detail that was redrawn by the model.
    rgb = np.asarray(im)
    l, a, b = np.moveaxis(lab(rgb), -1, 0)
    quantiles = lambda v: np.round(np.percentile(v, [5, 50, 95]), 4).tolist()
    result = dict(size=im.size, L=quantiles(l), C=quantiles(np.hypot(a, b)),
                  meanAB=[round(float(a.mean()), 4), round(float(b.mean()), 4)])
    return result, lab(np.asarray(im.resize(GRID, Image.Resampling.BOX)))


def capture(folder: Path, name: str, stock: bool):
    import numpy as np
    from PIL import Image

    report = json.loads((folder / "run.json").read_bytes())
    plan = json.loads((folder / "plan.settings.json").read_bytes())
    c = report["config"]
    frame = c["frames"] - 1
    if (report["warnings"] or report["errors"] or frame not in c["capture"]
            or c["camera"] != name or c["vr"] or c["fsr"] or c["debug"]
            or c["planSha256"] != plan["sha256"] or ("paintSha256" in plan) == stock
            or c["parametersSha256"] != project.digest(folder / "parameters.bin")):
        raise ValueError(f"Unverified capture in {folder}")
    path = folder / f"{frame}-image.png"
    im = Image.open(path).convert("RGB")
    data = np.fromfile(path.with_suffix(".bin"), np.uint8).reshape(c["height"], c["width"], 4)
    if not np.array_equal(data[:, :, :3], np.asarray(im)):
        raise ValueError(f"The PNG is not the native RGB readback of frame {frame}")
    return path, c, plan


def compare_camera(root: Path, dest: Path, refs: Path, camera: str, stock: str, paint: str):
    import numpy as np
    from PIL import Image

    a, ca, sa = capture(root / "stock/runs" / f"{stock}-{camera}", camera, True)
    b, cb, sb = capture(root / "runs" / f"{paint}-{camera}", camera, False)
    for field in ("parametersSha256", "playerSha256", "programSha256", "width", "height",
                  "frames", "warmup", "rays", "bounces", "views", "fps", "exposure"):
        if ca[field] != cb[field]:
            raise ValueError(f"Different {field} for {camera}")
    immutable = lambda s: {f["name"]: f["sha256"] for f in s["files"]
                           if f["name"] not in ("lights", "materials", "lightGrid")}
    if immutable(sa) != immutable(sb):
        raise ValueError("Geometry, noise or probe data differ between runs")
    paths = {"stock": a, "reference": refs / f"{camera}.png", "paint": b}
    images, tiles, metrics = {}, {}, {}
    for key, path in paths.items():
        im = Image.open(path)
        if "A" in im.getbands() and im.getchannel("A").getextrema() != (255, 255):
            raise ValueError(f"Composite transparent pixels before measuring {path}")
        images[key] = im.convert("RGB")
        metrics[key], tiles[key] = measure(images[key])
        metrics[key]["sha256"] = project.digest(path)
        metrics[key]["file"] = f"{camera}-{key}.png"
        shutil.copyfile(path, dest / metrics[key]["file"])
    for key in ("stock", "paint"):
        dist = np.linalg.norm(tiles[key] - tiles["reference"], axis=-1)
        metrics[key]["meanDeltaE76"] = round(float(dist.mean()), 4)
    result = dict(title=CAMERAS[camera], images=metrics, parametersSha256=ca["parametersSha256"],
                  paintSha256=sb["paintSha256"], frame=ca["frames"] - 1, renderSize=images["paint"].size,
                  stockPlan=ca["planSha256"], paintPlan=cb["planSha256"], host=ca["playerSha256"])
    print(camera, "tile dE76", metrics["stock"]["meanDeltaE76"], "->",
          metrics["paint"]["meanDeltaE76"], flush=True)
    return result, images


def board(rows, columns, width):
    from PIL import Image, ImageDraw, ImageFont

    h, gap = round(width * 9/16), 4
    bar = round(width * .066)
    font = Path(os.environ.get("WINDIR", "C:/Windows")) / "Fonts/msyhbd.ttc"
    if font.is_file():
        face = ImageFont.truetype(str(font), round(bar * .43))
        titles = LABELS
    else:
        face = ImageFont.load_default(size=round(bar * .43))
        titles = dict(stock="Bistro", reference="Reference", paint="Bistro Paint")
    image = Image.new("RGB", ((width + gap) * len(columns) - gap,
                              (h + gap) * len(rows) - gap + bar), "#131819")
    draw = ImageDraw.Draw(image)
    for j, key in enumerate(columns):
        x = j * (width + gap)
        draw.text((x + bar * .42, bar * .48), titles[key], fill="#f2efe8", font=face, anchor="lm")
        for i, row in enumerate(rows):
            frame = row[key].resize((width, h), Image.Resampling.LANCZOS)
            image.paste(frame, (x, bar + i * (h + gap)))
    return image


def generate(root, refs, out, control="control", tag="final"):
    out.mkdir(parents=True, exist_ok=True)
    info = dict(grid=GRID, percentiles=[5, 50, 95], colorSpace="sRGB / CIELAB D65 2 degrees",
                metric="Mean delta E76 of 96x54 BOX averages in encoded sRGB, no registration",
                cameras={})
    rows = []
    for name in CAMERAS:
        data, images = compare_camera(root, out, refs, name, control, tag)
        info["cameras"][name] = data
        rows.append(images)
    for key in ("stockPlan", "paintPlan", "paintSha256", "host", "frame", "renderSize"):
        if len({str(d[key]) for d in info["cameras"].values()}) != 1:
            raise ValueError("Inconsistent " + key + " across camera captures")
    board(rows, ("reference", "paint"), 736).save(out / "preview.png")
    board(rows, ("stock", "reference", "paint"), 1024).save(out / "comparison.png")
    data = json.dumps(info, indent=2, ensure_ascii=False)
    (out / "measurements.json").write_text(data + "\n", encoding="utf-8")
    template = (project.HERE / "viewer.html").read_text(encoding="utf-8")
    (out / "index.html").write_text(template.replace("/*DATA*/null", data), encoding="utf-8")
    shutil.copyfile(project.BISTRO / "NOTICE.txt", out / "credits.txt")
    print(out / "index.html")
    return info


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=project.DEFAULT_SOURCE)
    parser.add_argument("--root", type=Path, default=project.DEFAULT_ROOT)
    parser.add_argument("--references", type=Path, help="Folder containing counter.png, street.png and terrace.png")
    parser.add_argument("--output", type=Path)
    parser.add_argument("--tag", default="final")
    parser.add_argument("--control", default="control")
    args = parser.parse_args()
    project.configure(args.source.resolve())
    root = args.root.resolve()
    generate(root, args.references or root / "references", args.output or root / "results", args.control, args.tag)


if __name__ == "__main__":
    main()
