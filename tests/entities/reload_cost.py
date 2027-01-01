"""Interleave the same player with and without off-thread CPU candidate construction."""
import argparse
import json
import math
from pathlib import Path
import statistics
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/jobs"))
from check_reload import play, w


def files(player):
    base = player.parent
    used = [player, *base.glob('*.dll'), *(base / 'spv').rglob('*.spv')]
    return {str(item.relative_to(base)): w.sha(item) for item in sorted(used)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('player', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--inputs', required=True, type=Path)
    parser.add_argument('--workers', default=4, type=int)
    parser.add_argument('--rounds', default=5, type=int)
    parser.add_argument('--cases', choices=('rigid', 'cast'), default=('rigid', 'cast'), nargs='+')
    args = parser.parse_args()
    player, output, source = args.player.resolve(), args.output.resolve(), args.inputs.resolve()
    w.require(not output.is_relative_to(source), "input directory must be immutable")
    w.require(args.rounds > 0 and 0 <= args.workers <= 32, "invalid repetition or worker count")
    manifest = w.validate(source)
    output.mkdir(parents=True)
    report = {"binaries": files(player), "workload": w.sha(source / "workload.json"),
              "rounds": args.rounds, "workers": args.workers, "runs": []}
    for case in args.cases:
        spec = manifest["cases"][case]
        for name in spec["assets"]:
            w.require(w.sha(source / name) == w.sha(player.parent / name), f"wrong input asset {name}")
        markers = None
        for pair in range(args.rounds):
            for foreground in ((False, True) if pair % 2 else (True, False)):
                mode = "owner" if foreground else "background"
                folder = output / f"{case}-{pair:02d}-{mode}"
                run = play(player, folder, args.workers, source / spec["path"], manifest["settings"], spec,
                           swap=case == "cast", foreground=foreground)
                if markers is None:
                    markers = run["cut_markers"]
                w.require(run["cut_markers"] == markers, "changed markers at equivalent samples")
                w.require(len(run["models"]) == 3, "player lacks model preparation telemetry")
                for index, fields in enumerate(run["reports"]):
                    model = run["models"][index + 1]
                    # Arrival timestamps are on the same steady clock. Report
                    # detection-to-activation separately from the visible cut.
                    timing = {key: float(fields[key]) for key in
                              ("read_ms", "queue_ms", "decode_ms", "stage_ms", "dispatch_ms", "commit_ms")}
                    timing["read_to_commit_ms"] = sum(timing.values())
                    timing["prepare_assets_ms"] = float(model["prepare_assets_ms"])
                    timing["frame_ms"] = run["cut_frame_ms"][index]
                    w.require(all(math.isfinite(x) and x >= 0 for x in timing.values()), "invalid clock span")
                    charged = timing["commit_ms" if foreground else "stage_ms"]
                    w.require(timing["prepare_assets_ms"] <= charged + .01, "preparation accounting")
                    report["runs"].append({"pair": pair, "case": case, "mode": mode, "edit": index + 1,
                                           "evidence": str(folder.relative_to(output)), **timing})
    w.require(files(player) == report["binaries"] and manifest == w.validate(source),
              "player or workload changed")
    summary = {}
    for case in args.cases:
        for edit in (1, 2):
            sides = [[r for r in report["runs"] if r["case"] == case and r["edit"] == edit and r["mode"] == mode]
                     for mode in ("owner", "background")]
            w.require(all(len(side) == args.rounds for side in sides), "incomplete pairs")
            owner, background = sides
            item = {}
            for metric in ("commit_ms", "frame_ms", "read_to_commit_ms", "prepare_assets_ms"):
                deltas = [b[metric] - a[metric] for a, b in zip(owner, background, strict=True)]
                item[metric] = {"owner": statistics.median(x[metric] for x in owner),
                                "background": statistics.median(x[metric] for x in background),
                                "paired_delta": statistics.median(deltas),
                                "faster": sum(d < 0 for d in deltas), "paired": deltas}
            summary[f"{case}-{edit}"] = item
            print(case, edit, item["commit_ms"], flush=True)
    report["summary"] = summary
    (output / "summary.json").write_text(json.dumps(report, indent=2), encoding="utf8")


if __name__ == "__main__":
    main()
