"""Review tables for actual command samples and measured world-space contacts."""
from html import escape


def subject(row):
    where = escape(row["actor"]) + (" 左手" if row["side"]=="left" else " 右手")
    if row["section"]=="prop":
        return where+" ↔ 道具球"
    target = escape(row["other"]) + (" 左" if row["otherSide"]=="left" else " 右")
    return where+" ↔ "+target+("手" if row["section"]=="hand" else "腿")


def section(data, table, anchor, peak, number):
    parts = []
    controls = data.get("controls")
    if controls:
        rows = []
        for side,title in (("left","左手"),("right","右手")):
            item = controls[side]
            owners = " · ".join(f"{escape(k)} × {v}" for k,v in item["owners"].items())
            rows.append((title,owners,item["transitions"],item["untracked"],item["suppressed"]))
        parts.append(table("输入与设备状态", ("手","选中来源","初始与变化","设备未跟踪","按住但未解锁"),rows))
        parts.append(f'<p>选择 {controls["samples"]} 次，含离屏 {controls["offscreen"]} 次。'
                     f'右手物理实际消费 {controls["fixed"]} 步，其中取消标志置位 {controls["fixedCancellations"]} 步。'
                     f'设备观测 {controls["deviceObservations"]} 次。</p>')
        if controls["legacySamples"]:
            parts.append(f'<p>有 {controls["legacySamples"]} 条旧版输入缺少引擎帧号，按呈现顺序配对。'
                         '请同时提供同次运行的计时数据，确认没有跳过离屏求值。</p>')
        if "desktopEventMs" in controls:
            cost = controls["desktopEventMs"]
            parts.append(f'<p>桌面输入事件到绘制返回共 {cost["samples"]} 次，P95 {number(cost["p95"],3)} ms，'
                         f'最大值 {peak(cost,3)} ms。</p>')
        rows = []
        for side,title in (("left","左手"),("right","右手")):
            for e in controls[side]["changes"]:
                state = "取消" if e["cancelled"] else ("握持" if e["grip"] else "张开")
                rows.append((e["engineFrame"],title,escape(e["owner"]),state,e["tick"],
                             number(e["seconds"],5),number(e["sourceSeconds"],5)))
        rows = [(anchor(f),*values) for f,*values in sorted(rows)]
        parts.append(table("手部状态变化 · 每手前 64 条",
                           ("引擎帧","手","控制权","握力","当前步","排程 s","源输入 s"),rows))
        parts.append("<p>多步合并时，请查下方事件的实际消费步。源输入可能来自另一段录制，不能据此估算设备延迟。</p>")
        if "xr" in controls:
            timing = controls["xr"]
            rows = []
            for key,description in (("syncToBeginMs","同步到取得图像"), ("syncToSubmitMs","同步到绘制返回"),
                                    ("submitToEndMs","绘制到结束帧"), ("syncToEndMs","同步到结束帧")):
                row = timing["host"][key]
                rows.append((description,row["n"],number(row.get("p50"),3),number(row.get("p95"),3),
                             peak(controls.get("syncToSubmitMs"),3) if key=="syncToSubmitMs" else number(row.get("max"),3)))
            parts.append(table("OpenXR 主机时间",("阶段","样本","P50 ms","P95 ms","最大 ms"),rows))
            parts.append("<p>主机同步到绘制返回包含开启的诊断与渲染工作。失焦时不估算同步时间。这里无法测量头显实际显示时刻。</p>")
    mesh = data.get("mesh")
    if mesh:
        rows = []
        for pair in mesh["pairs"]:
            r = pair["closest"]
            point = "<br>".join(", ".join(number(x,5) for x in r[k]) for k in ("pointA","pointB"))
            triangles = f'{r["triangleA"]} / '+("—" if r["triangleB"] is None else str(r["triangleB"]))
            crossing = pair["maxCrossings"]
            rows.append((subject(r),pair["samples"],number(r["gapMm"],4),anchor(r["engineFrame"]),
                         pair["nearFrames"],pair["intersectingFrames"],pair["crossingFrames"],
                         f'{crossing["crossings"]} {anchor(crossing["engineFrame"])}' if crossing else "0",
                         number(r["penetrationMm"],4),point,triangles))
        parts.append(table("蒙皮表面与道具球",("测量对象","样本","最小间隙 mm","最近帧","±1 mm 帧",
                           "接触帧","横穿或穿入帧","峰值对数与帧","球内深度 mm","最近点 A / B 世界坐标 m","三角编号 A / B"),rows))
        parts.append(f'<p>{mesh["frames"]} 个呈现帧，{mesh["samples"]} 次三角形查询。'
                     f'两片开放网格只报告间隙与面片横穿。仅球形道具具有有符号间隙，'
                     f'穿入超过 {mesh["propLimitMm"]:g} mm 时提示。日志含两个见证点和三角编号。'
                     '没有测量的离屏采样保持空白。</p>')
    return "".join(parts)


def event_details(event):
    details = []
    if "controls" in event:
        row = event["controls"]
        cues = []
        for side,title in (("left","左"),("right","右")):
            state = "取消" if row[side+"Cancelled"] else ("握持" if row[side+"Grip"] else "张开")
            cues.append(f'{title} {escape(row[side+"Owner"])} {state}')
        details.append("求值输入 · "+" / ".join(cues))
    if "fixedInput" in event:
        row = event["fixedInput"]
        state = "取消" if row["rightCancelled"] else ("握持" if row["rightGrip"] else "张开")
        details.append(f'右手实际消费 · {escape(row["rightOwner"])} {state} · 源输入 {row["rightSourceSeconds"]:.5f} s')
    if "mesh" in event:
        row = event["mesh"]
        details.append(f'{subject(row)} · {row["gapMm"]:.4f} mm · 接触 {row["intersections"]} / 横穿或穿入 {row["crossings"]}')
    return details
