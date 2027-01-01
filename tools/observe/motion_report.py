"""Human-readable companion for the structured motion evidence. All paths are local."""
from __future__ import annotations

from html import escape

from PIL import Image

import media
import dynamics_report
import interaction_report
import framing
import fingers
import depth_evidence
import target_report
import turns
import solids
import stage
import review_clips


def raster_caption(detail):
    def hand(actor, side):
        return escape(actor) + (" 左手" if side == "left" else " 右手")

    kind = detail["kind"]
    if kind == "surface":
        name = hand(detail["actor"], detail["side"])
        target = {"prop": "球体", "hand": "手", "leg": "腿"}[detail["section"]]
        if detail["other"]:
            target = escape(detail["other"]) + (" 左" if detail["otherSide"] == "left" else " 右") + target
        name = f'{name} ↔ {target} · 间隙 {detail["gapMm"]:.4f} mm · 穿越 {detail["crossings"]}'
        if detail.get("triangleA") is not None:
            name += f' · 三角形 A {detail["triangleA"]}'
        if detail.get("triangleB") is not None:
            name += f' / B {detail["triangleB"]}'
    elif kind == "solid":
        name = solids.caption(detail) + f' · 实体间隙 {detail["gapMm"]:.4f} mm · 三角形 {detail["triangleA"]}'
    elif kind == "stage":
        name = (stage.caption(detail)+f' · 间隙 {detail["gapMm"]:.4f} mm · 组内横穿 {detail["crossings"]} 对 · '
                +stage.witness(detail))
    elif kind == "digit":
        name = (hand(detail["actor"], detail["side"]) + " · " + fingers.REGIONS[detail["digit"]] +
                f'（蒙皮估计）· 间隙 {detail["gapMm"]:.4f} mm · 0.25 mm 壳层 {detail["within025Mm2"]:.4f} mm²')
    elif kind == "palm":
        name = hand(detail["actor"], detail["side"]) + " · 掌心"
        if "reach" in detail:
            name += f' ↔ 目标 · 权重 {detail["reach"]:.3f}'
    elif kind == "eyes":
        name = escape(detail["actor"]) + " · 双眼中心"
    elif kind == "body":
        space = "体轴" if detail["space"] == "body" else "世界轴"
        name = f'刚体 {detail["body"]} · 点 {detail["marker"]} · {space}'
    else:
        name = "球体中心"
        if detail.get("radiusM"):
            name += "（中心深度含半径，球面另查目标表）"
    if detail["anchorOnly"]:
        name += " · 画面为合成曝光，坐标仅取锚点时刻"
    for point, eyes in detail["points"].items():
        cells = []
        for side, eye in eyes.items():
            if "depth" not in eye:
                continue
            sample = eye["depth"]
            text = ("左眼" if side == "left" else "右眼") + " " + depth_evidence.LABELS[sample["status"]]
            if "deltaMm" in sample:
                text += (f' {sample["deltaMm"]:+.3f} mm'
                         f'（邻域 {sample["minDeltaMm"]:+.3f} 至 {sample["maxDeltaMm"]:+.3f}）')
            cells.append(text)
        if cells:
            name += "<br>" + point[-1] + "　" + " · ".join(cells)
    return name


def raster_summary(views):
    if views is None:
        return ""
    result = (f'<h3>双目光栅定位</h3><p>{views["samples"]} 次绘制 · {views["presented"]} 次展示 · '
              f'头显 {views["headset"]} 次 · 排除不一致样本 {views["rejected"]} 次。'
              f'{views["points"]} 个定位点中 {views["insideBoth"]} 个位于双眼视锥内。')
    for key, title, unit in (("viewIpdMm", "眼距", "mm"), ("viewFocusM", "对焦", "m"),
                             ("viewConvergenceM", "会聚", "m")):
        if key in views:
            a, b = views[key]
            result += f' {title} {a:.4f}–{b:.4f} {unit}。'
    result += '</p>'
    if "depth" in views:
        depth = views["depth"]
        result += (f'<p>有效 EXR 锚点 {depth["loaded"]} 份，其中合成曝光 {depth["integrated"]} 份。'
                   f'未附 Z {depth["missing"]} 份，排除 {depth["excluded"]} 份。'
                   '残差为投影点轴向深度减去中心像素 Z，正值表示像素表面更近。'
                   f'按 3 × 3 邻域核对，容差 {depth["toleranceMm"]:g} mm。'
                   '边缘覆盖、多重采样深度解析、深度坡度和合成曝光会影响判断，不据此判定整次曝光的可见性。</p>')
    if views["details"]:
        result += ('<p>下方局部图分别按左右眼原始像素放大。绿色 A 是首个定位点，橙色 B 是另一表面或编排目标。'
                   '以左上角为原点，像素中心偏移 0.5。光栅坐标只表示投影位置，未追踪后续滤镜位移和头显合成变换。</p>')
    return result


def thumbnails(out, locations, rows, pictures, size, stereo):
    tile = media.fit(size, 288, 190, enlarge=True)
    for i, location in enumerate(locations):
        center = location["movieIndex"]
        cells = [(center-1, 0), (center, 0)]
        if stereo:
            cells.append((center, 1))
        cells.append((center+1, 0))
        strip = Image.new("RGB", (tile[0] * len(cells), tile[1] + media.HEADER), media.BG)
        images = {}
        for column, (position, eye) in enumerate(cells):
            if not 0 <= position < len(rows):
                continue
            frame = rows[position]["frame"]
            if frame not in images:
                images[frame] = pictures(frame)
            description = f"f{frame:06d}   {'R' if eye else 'L'}"
            if position == center:
                if "exposureIndex" in location:
                    description += "   integrated"
                elif not location["exact"]:
                    description += "   nearest"
            cell = media.labelled(images[frame][eye], tile, description,
                                  media.ACCENT if position == center else media.FG)
            strip.paste(cell, (column * tile[0], 0))
        location["thumbnail"] = f"location-{i:02d}.png"
        strip.save(out / location["thumbnail"], compress_level=2)
    return locations


def section(report):
    motion = report.get("motion")
    if motion is None:
        return ""
    files = report["artifacts"]
    video = "timeline.mp4" in files
    locs = {loc["engineFrame"]: loc for loc in motion["locations"]}

    def number(value, digits=2):
        return "—" if value is None else f"{value:.{digits}f}"

    def anchor(frame):
        mark = f"#{frame}"
        loc = locs.get(frame)
        if not loc:
            return mark
        return f'<a href="#motion-{frame}">{mark}</a>'

    def peak(sample, digits=2):
        return "—" if not sample else f'{number(sample["value"], digits)} {anchor(sample["engineFrame"])}'

    def table(title, headers, rows):
        if not rows:
            return ""
        head = "".join(f"<th>{h}</th>" for h in headers)
        body = "".join("<tr>" + "".join(f"<td>{c}</td>" for c in row) + "</tr>" for row in rows)
        return f'<h3>{title}</h3><div class="scroll"><table><thead><tr>{head}</tr></thead><tbody>{body}</tbody></table></div>'

    def hand(name, side):
        return escape(name) + (" 左" if side == "left" else " 右")

    def pair(item):
        return hand(item["a"], item["aSide"]) + " ↔ " + hand(item["b"], item["bSide"])

    links = {"actors.csv": "角色逐帧", "palms.csv": "手面逐帧", "events.csv": "事件时间",
             "landmarks.csv":"关节速度", "probes.csv":"抓取探针", "bodies.csv":"刚体状态",
             "joints.csv":"约束反力", "exposures.csv":"摄影子样本", "inputs.csv":"双手求值",
             "fixed-inputs.csv":"物理输入", "controllers.csv":"控制器观测", "mesh.csv":"网格见证点",
             "reach.csv":"掌心目标", "camera.csv":"镜头跟随", "views.csv":"实际双目采样",
             "projections.csv":"光栅坐标", "fingers.csv":"蒙皮分区", "finger-hands.csv":"球面近接",
             "targets.csv":"道具取景", "target-actors.csv":"演员与道具", "target-spans.csv":"取景区间"}
    links["actor-turns.csv"] = "掌心和注视方向"
    links.update({"solids.csv":"实体间隙","solid-spans.csv":"穿入区间"})
    links.update({"stage.csv":"场景网格","stage-spans.csv":"横穿区间"})
    links["review-clips.csv"] = "前后帧索引"
    parts = ['<section class="motion"><h2>角色、交互和时序</h2>']
    parts.append('<p>' + "".join(f'<a href="{key}">{text}</a>' for key, text in links.items() if key in files) + '</p>')
    parts.append('<p>表中 # 为引擎帧。图中 f 为保存的图像编号。空值表示没有观测，缩略图只取已有画面。</p>')
    stats = motion["timing"]
    if stats["metrics"]:
        rows = []
        for key, label in (("frame_ms", "应用"), ("gpu_ms", "渲染 GPU"), ("physics_ms", "物理"),
                           ("wait_ms", "等待"), ("submit_ms", "提交")):
            cost = stats[key]
            if cost is not None:
                rows.append((label, number(cost["p95"]), peak(cost)))
        parts.append(table(f'引擎 {stats["metrics"]} 帧 · 呈现 {stats["presented"]} 帧 · 有图 {stats["saved"]} 帧',
                           ("测量", "P95 ms", "峰值 ms 与帧"), rows))
        parts.append(f'<p>仿真状态未采样 {stats["validityUnknown"]} 帧，失效 {stats["invalid"]} 帧。'
                     f'GPU 计时未取得 {stats["gpuUnmeasured"]} 帧。</p>')
    rows = []
    for actor in motion["actors"]:
        gaze = actor["gazePeakDeg"]
        cells = [escape(actor["name"]), actor["samples"]]
        for side in ("left", "right"):
            foot = actor[side]
            cells.append(f'{foot["spans"]} 段 · {peak(foot["driftMm"], 4)}')
        cells += [f'{actor["qualified"]-actor["unavailable"]} / {actor["qualified"]}',
                  peak(gaze), peak(actor["closestCenterMm"]), peak(actor["minGapMm"], 3)]
        rows.append(cells)
    if rows:
        parts.append(table("角色测量", ("角色", "样本", "左脚漂移 mm", "右脚漂移 mm", "有效 / 高权重",
                                  "视线最大偏角 °", "最近掌心 mm", "最小间隙 mm"), rows))
        limits = motion["limits"]
        parts.append(f'<p>脚底漂移按连续支撑期间相对起点的水平位移计算，超过 {limits["slipMm"]:g} mm 提示复核。'
                     f'视线取头部和眼控的合成估计，注意力权重至少 {limits["attentionMin"]:g} 才检查 {limits["gazeDeg"]:g}° 阈值。'
                     '这些数字无法判断瞳孔的实际朝向、表情意图或脚部是否符合表演。</p>')
    rows = []
    for data in motion["pairs"]:
        rows.append((pair(data), f'{data["projected"]} / {data["samples"]}', peak(data["minGapMm"], 3),
                     data["nearFrames"], peak(data["maxNearAreaMm2"], 0), peak(data["maxOverlapMm"], 3),
                     data["overlappingFrames"]))
    if "palm_audit" in motion["sources"]:
        parts.append(table("双手表面测量", ("配对", "共同投影 / 记录", "最小间隙 mm", "近接帧", "近接峰值 mm²",
                                  "重叠峰值 mm", "超 1 mm 帧"), rows))
        if not rows:
            parts.append('<p>手面日志没有候选配对记录。</p>')
        parts.append('<p>掌心距离只描述骨骼位置。手面测量以 1 mm 栅格沿共同掌面法线估计，单条射线只保留一段实体。'
                     '近接表示间隙在 ±1 mm 内。缺少共同投影时无法测量该帧间隙。</p>')
    parts.append(dynamics_report.section(motion.get("dynamics"),table,anchor,peak,number))
    parts.append(turns.section(motion.get("turns"),table,anchor,peak,number))
    parts.append(solids.section(motion.get("solids"),table,anchor,number))
    parts.append(stage.section(motion.get("stage"),table,anchor,number))
    parts.append(review_clips.section(motion.get("clips",[])))
    parts.append(interaction_report.section(motion, table, anchor, peak, number))
    parts.append(framing.section(motion.get("framing"), table, anchor, peak, number))
    parts.append(target_report.section(motion,table,anchor,peak,number))
    parts.append(fingers.section(motion.get("fingers"), table, peak, number))
    parts.append(raster_summary(motion.get("views")))
    events = []
    for event in motion["events"]:
        details = []
        metadata = [escape(str(event[k])) for k in ("owner", "hand") if k in event]
        if event.get("cancelled") is True:
            metadata.append("已取消")
        if metadata:
            details.append(" · ".join(metadata))
        for a in event["actors"]:
            gaze = number(a["gazeDeg"]) + ("°" if a["gazeDeg"] is not None else "")
            detail = (f'{escape(a["actor"])} · 漂移 {number(a["leftDriftMm"], 3)} / '
                      f'{number(a["rightDriftMm"], 3)} mm · 视线 {gaze} · 权重 {number(a["attention"])}')
            if "nearestCenterMm" in a:
                near = hand(a["partner"], a["partnerSide"])
                side = "左" if a["nearestSide"] == "left" else "右"
                detail += f' · {side} ↔ {near} 掌心 {number(a["nearestCenterMm"])} mm'
            details.append(detail)
        for p in event["palms"]:
            details.append(f'{pair(p)} · 间隙 {number(p["gapMm"], 3)} mm · 近接 {p["withinMm2"]} mm² · '
                           f'重叠 {number(p["peakOverlapMm"], 3)} mm')
        details.extend(dynamics_report.event_details(event))
        details.extend(interaction_report.event_details(event))
        if "solid" in event:
            details.append(solids.caption(event["solid"]) + f' · 间隙 {event["solidMinGapMm"]:.4f} mm')
        if "stage" in event:
            details.append(stage.caption(event["stage"]) + f' · 最近 {event["stageMinGapMm"]:.4f} mm · '
                           f'全帧横穿 {event["stageCrossings"]} 对 · '+stage.witness(event["stage"]))
        for item in event.get("fingers", []):
            details.append(f'{fingers.hand(item)} · 球面最小间隙 {item["gapMm"]:.4f} mm · '
                           f'0.25 mm 壳层 {item["within025Mm2"]:.3f} mm²')
        if "reachErrorMm" in event:
            details.append(f'全权重掌心目标最大误差 {event["reachErrorMm"]:.5f} mm')
        if "camera" in event and not event["camera"]["headset"]:
            camera=event["camera"]
            details.append(f'对焦 {camera["focusM"]:.4f} m · 会聚 {camera["convergenceM"]:.4f} m')
        if event["findings"]:
            details.append(escape(", ".join(event["findings"])))
        events.append((escape(event["name"]), anchor(event["engineFrame"]), number(event["transport"], 4),
                       event["tick"], event.get("tickLag", "—"), number(event.get("lagMs")), "<br>".join(details) or "—"))
    if events:
        parts.append(table("事件发生帧", ("名称", "帧", "事件 s", "事件 tick", "固定步差", "采样差 ms", "同帧测量"), events))
        parts.append('<p>采样差为当前帧时间减事件时间。一个展示帧可以汇集多个固定步事件。动作数据取该帧的观测，没有插值到事件时刻。</p>')
    if locs:
        parts.append('<h3>检查位置</h3><p>依次显示上一张左眼、定位帧、下一张左眼。双目时中间包含定位帧的右眼。</p>')
    for frame, loc in locs.items():
        title = " · ".join(escape(tag["title"]) for tag in loc["labels"])
        text = f'引擎 #{frame}'
        if not loc["exact"] and "tapWeight" not in loc:
            text += ' · 最近可用图像'
        if "exposureIndex" in loc:
            text += f' · 合成曝光 {loc["exposureIndex"]}'
        if "tapWeight" in loc:
            text += f' · 子样本权重 {loc["tapWeight"]:.5f}'
        if video:
            text = f'<button data-index="{loc["movieIndex"]}">{text}</button>'
        file = loc["thumbnail"]
        parts.append(f'<details open id="motion-{frame}"><summary>{text}　{title}</summary>'
                     f'<a href="{file}"><img loading="lazy" src="{file}" alt="引擎帧 {frame} 附近"></a>')
        if "raster" in loc:
            detail = loc["raster"]
            file = detail["file"]
            parts.append(f'<p>{raster_caption(detail)}</p>'
                         f'<a href="{file}"><img loading="lazy" src="{file}" alt="引擎帧 {frame} 局部"></a>')
        parts.append("</details>")
    return "".join(parts) + "</section>"
