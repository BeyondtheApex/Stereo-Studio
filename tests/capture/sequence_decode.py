"""Independently decode generated display PNGs, including alpha and row orientation."""
from pathlib import Path
import struct
import subprocess
import sys
import zlib


def check(ok, why):
    if not ok:
        raise RuntimeError(why)


def decode(path, allow_stb=False):
    raw = path.read_bytes()
    check(raw[:8] == b"\x89PNG\r\n\x1a\n", f"{path} PNG signature")
    pos = 8
    blocks = []
    colors = {b'sRGB': b'\x01', b'gAMA': struct.pack('>I', 45455),
              b'cHRM': struct.pack('>8I', 31270, 32900, 64000, 33000, 30000, 60000, 15000, 6000)}
    while pos < len(raw):
        n, tag = struct.unpack_from(">I4s", raw, pos)
        data = raw[pos + 8:pos + n + 8]
        crc = struct.unpack_from(">I", raw, pos + 8 + n)[0]
        check(zlib.crc32(tag + data) == crc, f"{path} failed CRC")
        if tag == b"IHDR":
            w, h, depth, mode, compression, filtering, interlace = struct.unpack(">IIBBBBB", data)
            check((depth, mode, compression, filtering, interlace) == (8, 6, 0, 0, 0), f"{path} expected RGBA8")
        if tag == b"IDAT":
            blocks.append(data)
        if tag in (b'sRGB', b'gAMA', b'cHRM'):
            check(not blocks and colors.pop(tag, None) == data, f"{path} wrong or duplicate color metadata")
        pos += 12 + n
    check(pos == len(raw) and tag == b"IEND", f"{path} missing PNG end")
    check(not colors, f"{path} missing color metadata")
    data = zlib.decompress(b"".join(blocks))
    stride = w * 4 + 1
    check(len(data) == h * stride, f"{path} invalid DEFLATE length")
    previous = bytes(w * 4)
    pixels = bytearray()
    for y in range(h):
        kind = data[y * stride]
        row = data[y * stride + 1:(y + 1) * stride]
        if kind == 2:
            row = bytes((a + b) & 255 for a, b in zip(previous, row))
        elif allow_stb and kind in (1, 3, 4):
            row = bytearray(row)
            for i, x in enumerate(row):
                a, b, c = (row[i - 4] if i >= 4 else 0), previous[i], (previous[i - 4] if i >= 4 else 0)
                estimate = a + b - c
                paeth = min((a, b, c), key=lambda t: abs(estimate - t))
                row[i] = (x + {1: a, 3: (a + b) // 2, 4: paeth}[kind]) & 255
        else:
            check(kind == 0, f"{path} unexpected filter {kind}")
        previous = row
        pixels.extend(row)
    return w, h, pixels


def main(executable, root):
    result = subprocess.run([executable, root], text=True, capture_output=True, check=False, timeout=40)
    check(result.returncode == 0, result.stdout + result.stderr)
    run = next(line[4:] for line in result.stdout.splitlines() if line.startswith("run="))
    directory = Path(root) / run / "exact"
    count = 0
    for frame in [*range(1, 17), 18]:
        for layer in range(1 if frame % 3 == 0 else 2):
            file = directory / (f"f{frame}" + ("-right" if layer else "") + ".png")
            w, h, data = decode(file)
            check((w, h) == ((1, 1) if frame == 1 else (129 + frame * 7, 51 + frame)), f"{file} wrong size")
            expected = bytearray()
            for y in range(h):
                for x in range(w):
                    expected.extend(((x * 3 + frame) & 255, (y * 7 + layer * 41) & 255,
                                     (x + y * 2 + 31 * layer) & 255, (x * 5 + y * 9 + layer * 17) & 255))
            check(data == expected, f"{file} wrong decoded RGBA or snapshot lifetime")
            count += len(data)
    print(f"Independent RGBA8 decode: {count} exact channel values")


if __name__ == "__main__":
    main(*sys.argv[1:])
