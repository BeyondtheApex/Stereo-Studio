"""Replay only matching, independent batches of the multi-source solver controls."""
import argparse
import csv
import json
from pathlib import Path
import statistics
from types import SimpleNamespace

from surface_cost import BASE, FRAMES, HZ, ORDERS, WARM, check, compare, load, save

LABELS = ("A", "repeat", "replay", "live")


def aggregate(player, folders):
    check(len(set(folders)) == len(folders) >= 2, "Use two or more distinct timing folders")
    frozen = None
    evidence = set()
    series = {label: [] for label in LABELS}
    cycles = {label: [] for label in LABELS}
    for folder in folders:
        observed = compare(SimpleNamespace(player=player, out=folder), False)
        check(observed == load(folder/"report.json"), "Stale or altered batch "+str(folder))
        frozen = frozen or observed["frozen"]
        check(frozen == observed["frozen"], "Changed GPU, player, inputs, graph work or transfer budget")
        for i, order in enumerate(ORDERS):
            group = observed["trials"][i*len(order):(i+1)*len(order)]
            base = BASE[i]
            duplicate, = [j for j, arm in enumerate(order) if arm == "A" and j != base]
            for label, j in zip(LABELS, (base, duplicate, order.index("B"), order.index("C")), strict=True):
                run = group[j]
                check(run["csv"] not in evidence, "Repeated timing samples")
                evidence.add(run["csv"])
                series[label].append(run)
                path = folder/f"{i}-{j}-{order[j]}.csv"
                for line in csv.DictReader(path.read_text(encoding="utf8").splitlines()):
                    cycles[label].append(float(line["record_submit_ms"])+float(line["wait_ms"]))

    def measures(get):
        data = {label: [get(entry) for entry in items] for label, items in series.items()}
        medians = {label: statistics.median(values) for label, values in data.items()}
        differences = {}
        for label in LABELS[1:]:
            delta = [100*(b-a)/a for a, b in zip(data["A"], data[label], strict=True)]
            differences[label] = dict(percent=delta, median=statistics.median(delta))
        return dict(medians=medians, paired=differences)

    clocks = dict(mean_sample_us=measures(lambda entry: entry["mean_sample_us"]))
    for key in series["A"][0]["ms"]:
        for stat in ("median", "p95", "p99"):
            clocks[key+"_"+stat] = measures(lambda entry: entry["ms"][key][stat])
    tails = {}
    for label, values in cycles.items():
        check(len(values) == len(folders)*len(ORDERS)*(FRAMES-WARM), "Incomplete frame history")
        tails[label] = dict(count=len(values), maximum_ms=max(values),
                            over_display=sum(t > 1000/HZ for t in values),
                            over_7_78=sum(t > 7.78 for t in values), over_11_11=sum(t > 11.11 for t in values))
    return dict(inputs=frozen, processes=len(evidence), clocks=clocks, tails=tails)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--player", type=Path, required=True)
    parser.add_argument("--out", type=Path)
    parser.add_argument("folders", type=Path, nargs="+")
    args = parser.parse_args()
    report = aggregate(args.player.resolve(strict=True), [p.resolve(strict=True) for p in args.folders])
    if args.out:
        check(not args.out.exists(), "This comparison already exists")
        save(args.out, report)
    print(json.dumps(dict(processes=report["processes"], p95=report["clocks"]["cycle_ms_p95"],
                          tails=report["tails"]), indent=2))
