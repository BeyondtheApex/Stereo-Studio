"""Compare rendered 8-bit RGB frames. Keep the existing publication test's strict bounds."""
from pathlib import Path


def compare_frames(a: Path, b: Path, *, exact=True):
    from PIL import Image, ImageChops

    files = sorted(p.name for p in a.glob("*.png"))
    if not files or files != sorted(p.name for p in b.glob("*.png")):
        raise ValueError(f"Missing or mismatched frame sets {a} and {b}")
    changed = channels = peak = 0
    worst = total = 0.
    for name in files:
        path, other = a / name, b / name
        if path.read_bytes() == other.read_bytes():
            continue
        changed += 1
        with Image.open(path) as left, Image.open(other) as right:
            if left.size != right.size:
                raise ValueError(f"Frame dimensions differ for {name}")
            w, h = left.size
            hist = ImageChops.difference(left.convert("RGB"), right.convert("RGB")).histogram()
        count = sum(n for i, n in enumerate(hist) if i % 256)
        mae = sum(n * (i % 256) for i, n in enumerate(hist)) / (w * h * 3)
        # FEM reduction and particle neighbor order can change a sparse silhouette.
        if (exact and count) or count >= .001 * (w * h * 3) or mae >= .01:
            raise ValueError(f"Frame {name} has {count} changed channels and {mae:.9g} MAE")
        channels += count
        total += mae
        worst = max(worst, mae)
        peak = max(peak, max(i % 256 for i, n in enumerate(hist) if n))
    return dict(images=len(files), changed=changed, channels=channels, peak=peak,
                worstMae=worst, meanMae=total / len(files))
