"""Exercise regression decisions with the real report and isolated mutations."""
import copy
from pathlib import Path
import sys
from compare_runs import compare,read,snapshot

def verify(report):
    first=snapshot(report)
    assert not compare(first,report)["review"]
    trial=copy.deepcopy(first)
    trial["build"]["program"]="new"
    assert compare(first,trial)["changed"]==["program"]
    # A single spike wider than the paired delta should remain visible but
    # should not by itself fail a two-run throughput comparison.
    trial["runs"]["native"][0]["gpu"]*=1.4
    assert not compare(first,trial)["review"]
    for item in trial["runs"]["native"]:
        item["gpu"]=max(r["gpu"] for r in first["runs"]["native"])*1.25
    trial["quality"]["counter"]["reconstruction"]-=.02
    trial["still"]["fsr"]+=.3
    assert len(compare(first,trial)["review"])==3
    for key in first["workload"]:
        other=copy.deepcopy(first)
        other["workload"][key]="different"
        try:
            compare(first,other)
        except ValueError as e:
            assert key in str(e)
        else:
            raise AssertionError("Accepted a changed "+key)
    print("Verified repeat noise, timing and image failures, and rejection of",len(first["workload"]),"input changes")

if __name__=="__main__":
    verify(read(Path(sys.argv[1])/"results/measurements.json"))
