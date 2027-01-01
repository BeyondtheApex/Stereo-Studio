"""Local storage for performance measurements."""
from contextlib import contextmanager
import json
import os
from pathlib import Path
import re
import tempfile
import time

WORK = Path(os.environ.get("FRAME_WORK", Path(__file__).resolve().parents[3] / "engine-work"))
LEDGER = WORK / "perf" / "results.json"


def valid_ref(path):
    if not isinstance(path, str) or not re.fullmatch(r"[a-zA-Z0-9_+./-]+", path):
        return False
    return path.startswith("../engine-work/") and all(
        part not in ("", ".", "..", ".git") for part in path.split("/")[2:])


def read(file=LEDGER):
    if not file.exists():
        return {}
    return json.loads(file.read_text(encoding="utf-8-sig"))


@contextmanager
def locked(file):
    file.parent.mkdir(parents=True, exist_ok=True)
    lock = file.with_name(file.name + ".lock")
    end = time.monotonic() + 10
    while True:
        try:
            lock.mkdir()
            break
        except FileExistsError:
            if time.monotonic() > end:
                raise ValueError(f"Performance ledger busy: {lock}")
            time.sleep(.04)
    try:
        yield
    finally:
        lock.rmdir()


def write(file, book):
    data = json.dumps(book, indent=2, ensure_ascii=False, allow_nan=False)
    with tempfile.NamedTemporaryFile("w", encoding="utf-8", delete=False,
                                     dir=file.parent, prefix=".results-") as tmp:
        path = Path(tmp.name)
        tmp.write(data + "\n")
    try:
        os.replace(path, file)
    finally:
        path.unlink(missing_ok=True)
