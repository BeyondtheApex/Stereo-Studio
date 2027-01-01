"""Offline, deterministic review of rendered stereo sequences and synthetic camera takes."""
from __future__ import annotations

import argparse
from collections import Counter
from contextlib import ExitStack
import csv
import html
import json
from pathlib import Path
import sys
import time

import numpy as np
from PIL import Image

import media
import motion
import motion_report
from metrics import Source, Temporal, difference, sample_size


def parse(argv):
    args = argparse.ArgumentParser(description=__doc__)
    source = args.add_mutually_exclusive_group(required=True)
    source.add_argument("--input", type=Path, help="PNG sequence directory or studio_capture take")
    source.add_argument("--telemetry-only", action="store_true", help="Inspect native logs without borrowing images")
    args.add_argument("--out", required=True, type=Path, help="new or empty report directory")
    args.add_argument("--reference", type=Path, help="compare matching frame IDs in this baseline")
    args.add_argument("--fps", default=60., type=float, help="playback rate of saved frames")
    args.add_argument("--frame-step", "--stride", type=int, help="expected distance between saved frame IDs")
    args.add_argument("--stereo", default="auto", choices=("auto", "required", "mono"))
    args.add_argument("--keys", default=8, type=int, help="number of key frames, 2 to 24")
    args.add_argument("--no-video", action="store_true")
    args.add_argument("--video-width", default=1280, type=int, help="timeline longest edge, 64 to 8192")
    args.add_argument("--ffmpeg", help="path to local FFmpeg with libx264")
    args.add_argument("--black", default=.02, type=float, help="near-black Y' threshold")
    args.add_argument("--repeat-frames", default=2, type=int, help="minimum identical frame run length")
    args.add_argument("--flash", default=.08, type=float, help="global three-frame reversal threshold")
    args.add_argument("--flash-tile", default=.28, type=float, help="local three-frame reversal threshold")
    args.add_argument("--reference-limit", type=float, help="maximum allowed full-image RGB MAE, 0 to 1")
    args.add_argument("--strict", action="store_true", help="exit 1 on measured findings; exit 2 on errors")
    motion.arguments(args)
    config = args.parse_args(argv)
    if config.telemetry_only:
        clocks = ("actors","views","metrics","palm_audit","mesh_audit","solid_audit","stage_audit","finger_audit","probes","input_log")
        if not any(getattr(config,key,None) for key in clocks):
            args.error("--telemetry-only requires at least one frame clock, e.g. --actors or --metrics")
        if config.reference or config.view_depth or config.prop_control or config.stereo=="required":
            args.error("--telemetry-only cannot compare images, depth or require stereo")
        config.no_video = True
    motion.validate(args, config)
    if not .01 <= config.fps <= 1000 or (config.frame_step is not None and config.frame_step < 1):
        args.error("--fps must be in [0.01, 1000], --frame-step must be positive")
    if not 2 <= config.keys <= 24 or not 64 <= config.video_width <= 8192 or config.repeat_frames < 2:
        args.error("expected 2..24 keys, 64..8192 video width and repeat length >= 2")
    if not (0 <= config.black < 1 and 0 < config.flash <= 1 and 0 < config.flash_tile <= 1):
        args.error("invalid black or flash threshold")
    if config.reference_limit is not None and (not config.reference or not 0 <= config.reference_limit <= 1):
        args.error("--reference-limit needs --reference and a value in [0,1]")
    return config


def choose(rows, findings, count):
    # Endpoints, a small set of reproducible anomalies, then evenly fill the remaining gaps.
    selected = {0, len(rows) - 1}
    target = min(count, len(rows))
    groups = {}
    for event in findings:
        if event["movieIndex"] is not None:
            score = event.get("tileReversal", -event.get("meanY", 0))
            if event["kind"] not in groups or score > groups[event["kind"]][0]:
                groups[event["kind"]] = (score, event["movieIndex"])
    for kind in ("high_frequency", "black", "repeated", "missing_right", "same_eyes", "reference_change"):
        if len(selected) >= target:
            break
        if kind in groups:
            selected.add(groups[kind][1])
    if len(selected) < target:
        diffs = [(row.get("before" + eye, {}).get("mae", 0), row["movieIndex"])
                 for row in rows for eye in ("Left", "Right")]
        if max(diffs)[0] > 0:
            selected.add(max(diffs)[1])
    while len(selected) < target:
        span, start = max((b - a, a) for a, b in zip(sorted(selected), sorted(selected)[1:]))
        selected.add(start + span // 2)
    return sorted(selected)


def csv_rows(path, rows):
    columns = ["movieIndex", "movieSeconds", "frame", "sourceSeconds", "version", "leftFile", "rightFile"]
    if any("engineFrame" in row for row in rows):
        columns += ["engineFrame", "engineSeconds", "physicsTick"]
    for field in ("submission","exposureIndex","tapCount","distinctTicks","centroidSeconds",
                  "peakTravelMm","peakSpeedMps","peakDeltaVMps","peakAngularDegS",
                  "gripGapMm","publishedForceN","forceTick","leftOwner","rightOwner","leftGrip","rightGrip",
                  "leftSourceSeconds","rightSourceSeconds","xrSyncToSubmitMs","fixedSteps",
                  "meshGapMm","meshIntersections","meshCrossings","meshPropPenetrationMm",
                  "fingerGapMm","fingerInsideMm2","fingerWithin025Mm2","fingerWithin1Mm2","fingerHands",
                  "targetPoseReads","targetHostBytes","trackedTargets","targetsBothInside","targetsBothInView","targetsBeyondFocus",
                  "peakPalmStepDeg","peakGazeStepDeg",
                  "solidMinGapMm","solidPenetrationMm","solidCrossings","solidIntersections",
                  "stageMinGapMm","stageIntersections","stageCrossings","stagePartsCrossings",
                  "reachErrorMm","focusM","convergenceM","cameraStepMm","focusStepMm",
                  "viewFocusM","viewConvergenceM","viewIpdMm","viewHeadset","presentation"):
        if any(field in row for row in rows):
            columns.append(field)
    metrics = ["meanY", "darkFraction", "sameAsPrevious", "stepMAE", "reversal", "tileReversal", "tileXYXY"]
    deltas = ["mae", "peak", "changedChannels"]
    fields = [(eye, metric) for eye in ("left", "right") for metric in metrics]
    fields += [(pair, metric) for pair in ("stereo", "beforeLeft", "beforeRight") for metric in deltas]
    with path.open("x", encoding="utf-8", newline="") as file:
        writer = csv.writer(file)
        writer.writerow(columns + [f"{name}.{metric}" for name, metric in fields])
        for row in rows:
            writer.writerow([row.get(col) for col in columns] +
                            [row.get(name, {}).get(metric) for name, metric in fields])


def html_report(report, out):
    """A static local review page. No remote resources, requests or executable input strings."""
    count = report["count"]
    fps = report["settings"]["fps"]
    log_only = report["settings"]["telemetry_only"]
    title = "表演与交互日志" if log_only else "双目序列检查"
    summary = (f'{count} 个引擎样本' if log_only else
               f'{count} 帧　{report["size"][0]} × {report["size"][1]}　{fps:g} fps')
    note = ("只核对实际记录的日志。没有图像或影片，无法判断画面效果、遮挡和闪烁。" if log_only else
            "视频按有图的帧连续播放，缺口保留在记录中。点击帧号同步定位。差值图把预览的 RGB 绝对差放大四倍。"
            "数值检测不能判定视差舒适度、风格或动作质量。")
    files = report["artifacts"]
    kinds = "　".join(f"{k} × {v}" for k, v in sorted(report["counts"].items())) or "未触发检测规则"
    temporal = ("<p>high_frequency 表示三个已保存画面之间有颜色反转。抽帧和快速运动也会触发。"
                "请核对 sampleSeconds 和 windowSeconds，并回看同段完整帧率的序列。manifest 使用摄影锚点时间，"
                "playback_grid 按帧号间隔与设定帧率推算。</p>" if "high_frequency" in report["counts"] else "")
    headings = {"timeline": "左眼回放", "stereo": "同帧双眼与差值", "comparison": "基准、当前与差值", "keyframes": "关键帧"}
    sections = []
    for name in ("timeline", "stereo", "comparison"):
        if name + ".mp4" in files:
            sections.append(f'<section><h2>{headings[name]}</h2><video controls muted preload="metadata" src="{name}.mp4"></video></section>')
    sheets = []
    for name in ("keyframes", "stereo", "comparison"):
        if name + ".png" in files:
            sheets.append(f'<h2>{headings[name]}</h2><a href="{name}.png"><img loading="lazy" alt="{headings[name]}" src="{name}.png"></a>')
    entries = []
    for item in report["findings"][:300]:
        idx = item["movieIndex"]
        link = f'#{item["engineFrame"]}（无图）' if item.get("noImage") else f'f{item["frame"]:06d}'
        if idx is not None and sections:
            link = f'<button data-index="{idx}">{link}</button>'
        values = {k: v for k, v in item.items() if k not in ("frame", "kind", "movieIndex")}
        detail = html.escape(json.dumps(values, ensure_ascii=False))
        entries.append(f'<tr><td>{link}</td><td>{html.escape(item["kind"])}</td><td>{detail}</td></tr>')
    table = (f'<h2>检查位置 · {len(entries)} / {len(report["findings"])}</h2><div class="scroll"><table>{"".join(entries)}</table></div>'
             if entries else "")
    page = f"""<!doctype html><html lang="zh"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>{title}</title><style>
body{{max-width:1160px;margin:auto;padding:24px;background:#10151c;color:#e5ebf3;font:16px/1.55 system-ui}}
a,button{{color:#7fe0c6}}a{{margin-right:1.2em}}h2{{font-size:20px}}aside{{color:#ffcc84}}
img,video{{width:100%;height:auto}}video{{max-height:68vh;background:#07090c}}
.scroll{{max-height:42vh;overflow:auto}}table{{border-collapse:collapse;width:100%;font:14px/1.5 monospace}}
td{{padding:8px;border-top:1px solid #354051;vertical-align:top}}td:last-child{{overflow-wrap:anywhere}}
button{{border:1px solid #3e5959;background:none;border-radius:5px;padding:5px;cursor:pointer}}
.motion th{{text-align:left;padding:8px;background:#19303b;position:sticky;top:0}}
.motion td{{min-width:64px}}.motion details{{margin:16px 0}}.motion summary{{padding:8px 0;cursor:pointer}}
</style><h1>{title}</h1>
<p>{summary}　<a href="timeline.csv">逐帧指标</a><a href="report.json">完整记录</a></p>
<aside>{html.escape(kinds)}</aside>
{temporal}
<p>{note}</p>
{table}{"".join(sections)}{motion_report.section(report)}{"".join(sheets)}
<script>
document.querySelectorAll('button').forEach(button=>button.onclick=()=>{{
  const time=(Number(button.dataset.index)+0.25)/{fps};
  document.querySelectorAll('video').forEach(video=>{{video.pause();video.currentTime=time;}});
  document.querySelector('video').scrollIntoView({{block:'center'}});
}});
</script></html>"""
    (out / "index.html").write_text(page, encoding="utf-8")


def review_images(options,out):
    source = Source.open(options.input)
    reference = Source.open(options.reference) if options.reference else None
    series = source.frames
    first = next(iter(series))
    size = source.read(series[first], "left").size
    stereo = options.stereo == "required" or (
        options.stereo == "auto" and any(frame.right for frame in series.values()))
    exposures = any(f.shutter is not None for f in series.values())
    # Marker and event-triggered instantaneous shots are just as irregular as
    # integrated exposures. The producer's sequence number is the only implicit
    # continuity guarantee. Older manifests that omit it retain frame ordering.
    indexed = any(f.submission is not None for f in series.values())
    use_submission = (exposures or indexed) and options.frame_step is None
    known_gaps = {g["index"]:g.get("count",1) for g in source.gaps if g.get("index") is not None}
    options.frame_step = options.frame_step or 1
    audit = motion.Audit(options, source, size) if exposures or any(getattr(options, key) for key in motion.FILES) else None
    findings = list(source.gaps)
    if reference:
        findings.extend(dict(item, source="reference") for item in reference.gaps)
        for fid in sorted(reference.frames.keys() - series.keys()):
            findings.append({"kind": "missing_candidate", "frame": fid})
    eyes = ("left", "right") if stereo else ("left",)
    history = {eye: Temporal(eye, options, findings) for eye in eyes}
    rows = []

    def pictures(fid):
        def fetch(group, eye):
            if not group or fid not in group.frames or eye not in eyes:
                return None
            return group.read(group.frames[fid], eye, size)
        return (fetch(source, "left"), fetch(source, "right"),
                fetch(reference, "left"), fetch(reference, "right"))

    with ExitStack() as stack:
        movies = media.open_movies(stack, options, size, stereo)
        for index, (fid, frame) in enumerate(series.items()):
            if use_submission:
                if type(frame.submission) is not int or frame.submission < 0:
                    raise ValueError(f"invalid photo submission index for frame {fid}")
                expected = rows[-1]["submission"] + 1 if rows else 0
                # Explicit drops and missing PNGs already have their own finding.
                # Still split the temporal window at the gap via row['submission'].
                while expected<frame.submission and expected in known_gaps:
                    expected += known_gaps[expected]
                if expected != frame.submission:
                    findings.append({"kind":"submission_gap","frame":fid,
                                     "expected":expected,"actual":frame.submission})
            elif rows:
                expected = rows[-1]["frame"] + options.frame_step
                if expected != fid:
                    findings.append({"kind": "frame_step", "frame": fid, "previous": rows[-1]["frame"],
                                     "expected": expected, "actual": fid})
            images = pictures(fid)
            row = {"movieIndex": index, "movieSeconds": index / options.fps, "frame": fid, "version": frame.version,
                   "timeBasis": "manifest" if frame.time is not None else "playback_grid",
                   "sourceSeconds": frame.time if frame.time is not None else (fid - first) / options.frame_step / options.fps,
                   "leftFile": frame.left.relative_to(source.path).as_posix(),
                   "rightFile": frame.right.relative_to(source.path).as_posix() if stereo and frame.right else None}
            if use_submission:
                row["submission"]=frame.submission
            for i, eye in enumerate(eyes):
                image, baseline = images[i], images[i + 2]
                if image is None:
                    findings.append({"kind": "missing_" + eye, "frame": fid})
                    continue
                history[eye].update(image, row)
                if reference:
                    if baseline is None:
                        findings.append({"kind": "missing_reference", "frame": fid, "eye": eye})
                    else:
                        pair = row["before" + eye.title()] = difference(baseline, image)
                        pair["file"] = getattr(reference.frames[fid], eye).relative_to(reference.path).as_posix()
                        if options.reference_limit is not None and pair["mae"] > options.reference_limit:
                            findings.append({"kind": "reference_change", "frame": fid, "eye": eye, "mae": pair["mae"]})
            if images[1] is not None:
                row["stereo"] = difference(images[0], images[1])
                if row["stereo"]["changedChannels"] == 0:
                    findings.append({"kind": "same_eyes", "frame": fid})
            rows.append(row)
            media.write_movies(movies, images, fid, stereo)

    measurements = audit.finish(rows, findings, pictures, size, stereo) if audit else None
    lookup = {row["frame"]: row["movieIndex"] for row in rows}
    findings.sort(key=lambda event: (event["frame"], event["kind"], event.get("eye", "")))
    for event in findings:
        event["movieIndex"] = None if event.get("noImage") else lookup.get(event["frame"])
    selected = choose(rows, findings, options.keys)
    media.sheets(options, rows, findings, selected, pictures, size, stereo)
    csv_rows(out / "timeline.csv", rows)
    return dict(size=size,stereo=stereo,analysisSize=sample_size(size),keys=[rows[i]["frame"] for i in selected],
                durationSeconds=len(rows)/options.fps,frames=rows,findings=findings,motion=measurements,
                continuity="submission" if use_submission else "frame",
                domain="encoded RGB PNG. Full pixels for exact repeat and pair deltas. BOX samples for Y' and temporal reversals.")


def review_telemetry(options,out):
    audit = motion.Audit(options,None,None)
    if not audit.frames:
        raise ValueError("no native samples in telemetry logs")
    rows = [dict(frame=f,engineFrame=f,engineSeconds=c["time"],physicsTick=c["tick"],epoch=c["epoch"],
                 presented=c.get("presented"),presentation=c.get("presentation"),animationSeconds=c.get("animation_s"))
            for f,c in sorted(audit.frames.items())]
    findings = []
    measurements = audit.finish(rows,findings,None,None,False)
    findings.sort(key=lambda item:(item["frame"],item["kind"]))
    for item in findings:
        item["movieIndex"] = None
    columns = list(dict.fromkeys(k for row in rows for k in row))
    motion.write_table(out,"timeline.csv",columns,rows)
    return dict(size=None,stereo=None,analysisSize=None,keys=[],durationSeconds=None,frames=rows,
                findings=findings,motion=measurements,domain="native telemetry only, engine frame order")


def run(options):
    started = time.perf_counter()
    out = options.out = options.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    if any(out.iterdir()):
        raise ValueError(f"Refusing to replace files, specify a new or empty --out: {out}")
    report = review_telemetry(options,out) if options.telemetry_only else review_images(options,out)
    rows,findings = report["frames"],report["findings"]
    artifacts = sorted(p.name for p in out.iterdir() if p.suffix in (".png", ".csv", ".mp4"))
    settings = {key: value for key, value in vars(options).items()
                if key not in ("input", "reference", "out", *motion.FILES)}
    report.update(schema=1,input=str(options.input.resolve()) if options.input else None,
                  reference=str(options.reference.resolve()) if options.reference else None,
                  settings=settings,count=len(rows),artifacts=artifacts,
                  counts=dict(Counter(event["kind"] for event in findings)),
                  versions={"python":sys.version.split()[0],"numpy":np.__version__,"pillow":Image.__version__},
                  reviewSeconds=time.perf_counter()-started)
    if report["motion"] is None:
        del report["motion"]
    html_report(report, out)
    with (out / "report.json").open("x", encoding="utf-8") as file:
        json.dump(report, file, ensure_ascii=False, indent=2, allow_nan=False)
    print(json.dumps({"report": str(out / "index.html"), "count": len(rows),
                      "findings": report["counts"], "reviewSeconds": round(report["reviewSeconds"], 3)}))
    return int(options.strict and bool(findings))


if __name__ == "__main__":
    try:
        sys.exit(run(parse(sys.argv[1:])))
    except (ValueError, OSError, RuntimeError, OverflowError, Image.DecompressionBombError) as exc:
        print(f"observe: {exc}", file=sys.stderr)
        sys.exit(2)
