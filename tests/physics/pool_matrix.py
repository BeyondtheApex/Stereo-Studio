"""Replay matched per-tick cached storage, submission and trajectory evidence."""
import re

from provider_stress import check, digest

# Body count, publication slots and live channels (bit 0 pad, bit 1 fluid).
SHORT = ((65, 64, 0), (257, 2, 0), (513, 3, 0), (769, 4, 0), (801, 8, 0),
         (833, 2, 0), (1025, 3, 0), (2049, 4, 0), (4097, 2, 0), (4097, 4, 0),
         (4097, 8, 0), (257, 2, 1), (257, 3, 2), (257, 4, 3), (1025, 8, 1),
         (1025, 4, 2), (1025, 2, 3), (2049, 4, 3), (4097, 2, 3))
LONG = ((1025, 3, 0), (2049, 8, 0), (4097, 2, 3))


def compare_matrix(folder, mode):
    cases, steps = (SHORT, 74) if mode == "matrix" else (LONG, 960)
    file = folder / "matrix.log"
    lines = iter(file.read_text(encoding="utf8").splitlines())
    device = next(lines, "")
    check(device.startswith("device=") and "validation=1" in device, "Unidentified matrix device")

    def record(label, keys):
        row = next(lines, "")
        pattern = label + "".join(f" {key}=(\\d+)" for key in keys)
        match = re.fullmatch(pattern, row)
        check(match, f"Malformed {label}: {row}")
        return tuple(map(int, match.groups()))

    def read(case, ordinary):
        actual = record("mapped_case", ("bodies", "slots", "channels", "ordinary"))
        check(actual == (*case, ordinary), f"Unexpected matrix case {actual}")
        rows = []
        last = 0
        for i in range(steps+1):
            row = record("mapped_tick", ("tick", "used", "cached", "other", "reserved",
                                         "binds", "submits", "digest"))
            tick, used, cached, other, reserved, binds, submits, state = row
            check(tick == i and used > 0 and 0 <= cached <= reserved and used-cached <= other
                  and cached <= used and binds and submits > last and bool(state) == bool(i),
                  f"Invalid work for {case} at {i}")
            rows.append(row)
            last = submits
        idle, blocks = record("mapped_end", ("cached", "blocks"))
        check(bool(idle) == bool(blocks) and idle <= max(r[4] for r in rows),
              f"Invalid retirement for {case}")
        return rows, idle

    result = {}
    for spec in cases:
        key = "/".join(map(str, spec))
        before, retained = read(spec, 1)
        after, idle = read(spec, 0)
        for i, (a, b) in enumerate(zip(before, after, strict=True)):
            check(a[:4] == b[:4] and a[5:] == b[5:], f"Matrix work differs for {spec} at {i}")
            check(b[4] <= a[4], f"More cached memory for {spec} at {i}")
        check(idle <= retained, f"More cached memory retained for {spec}")
        result[key] = dict(ordinary=before[-1][4], initial=after[0][4], final=after[-1][4],
                           peak=max(r[4] for r in after), retained=retained, idle=idle,
                           submissions=after[-1][6], trajectory=after[-1][7])
    check(next(lines, None) is None, "Unexpected matrix records")
    return dict(device=device[7:], steps=steps, cases=result, evidence={"matrix": digest(file)})
