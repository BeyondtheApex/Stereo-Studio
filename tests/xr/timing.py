"""Probe private runtime timing with the same clock pairing as the offline image report."""
from pathlib import Path
import sys

sys.path.insert(0,str(Path(__file__).resolve().parents[2]/"tools"/"observe"))
from xr_timing import inspect,main,require,stats

if __name__=="__main__":
    main()
