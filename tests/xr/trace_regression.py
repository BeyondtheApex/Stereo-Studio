"""Round-trip the private runtime's API trace and prove that corrupt readings fail verification."""
from __future__ import annotations

import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from mock_run import test_environment
from verify_input import check,read,verify


def main():
    _,native,manifest=sys.argv
    native=Path(native).resolve(strict=True)
    with TemporaryDirectory(dir=Path.cwd()) as directory:
        out=Path(directory)
        env=test_environment(Path(manifest),out)
        env["STUDIO_TEST_XR_CHECK_PIXELS"]="1"
        subprocess.run([str(native),"controllers"],cwd=native.parent,env=env,check=True,timeout=45)
        source=out/"device.jsonl"
        counts=verify(source,frames=26,submitted=10)
        check(counts["unfocused"]==1,"missing focus race")
        mutations=[("sync",1,"focused",False),("grip",4,"gripChangeNs",42),
                   ("pose",6,"position",[0,0,0]),("pose",7,"orientationWxyz",[0,0,0,0]),
                   ("grip",1,"value",1.5),("frame",6,"poseMask",1),
                   ("pose",4,"flags",15),("pose",21,"orientationWxyz",[1,0,0,0]),
                   ("stop",11,"stopped",True),("frame",7,"stopMask",0),
                   ("pulse",3,"durationNs",95_000_000),("pulse",13,"submitted",True)]
        failed=out/"corrupt.jsonl"
        for kind,i,key,value in mutations:
            rows=read(source)
            item=next(row for row in rows if row["type"]==kind and row["frame"]==i)
            item[key]=value
            failed.write_text("".join(json.dumps(row)+"\n" for row in rows),encoding="utf-8")
            try:
                verify(failed,frames=26,submitted=10)
            except ValueError:
                continue
            raise ValueError(f"accepted a corrupt {kind} {key} at {i}")
        print(f"rejected_corrupt_traces={len(mutations)}")


if __name__=="__main__":
    main()
