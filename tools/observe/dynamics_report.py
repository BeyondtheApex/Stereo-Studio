"""Present physical measurements and their sampling boundaries in the offline report."""
from html import escape


def constraint(row):
    return escape(row["source"])+(f' · {row["body"]}' if row["body"] is not None else "")


def section(data, table, anchor, peak, number):
    if not data:
        return ""
    parts=[]
    steps=data["isolatedSteps"]
    if steps:
        rows=[]
        for point in steps[:24]:
            changes=[]
            for side,name in (("left","左脚"),("right","右脚")):
                change=point.get(side+"Transition")
                if change:
                    changes.append(name+("进入支撑" if change=="plant" else "解除支撑"))
            rows.append((escape(point["actor"]),point["landmark"],
                         f'{point["previousEngineFrame"]} → {anchor(point["engineFrame"])}',
                         number(point["travelMm"]),number(point["priorMps"],3),number(point["speedMps"],3),
                         number(point["nextMps"],3),"、".join(changes) or "—"))
        parts.append(table(f'单帧急跳候选 · {len(rows)} / {len(steps)}',
                           ("角色","位置","区间","位移 mm","前段 m/s","本段 m/s","后段 m/s","同期支撑变化"),rows))
        parts.append('<p>候选段位移至少 5 mm，速度至少是前后两段各自速度的 4 倍。'
                     '停顿、剪辑和有意快速动作也可能出现。候选只用于定位，未指定运动阈值时不计入告警。</p>')
    rows=[]
    for item in data["landmarks"]:
        rows.append((escape(item["actor"]),item["landmark"],peak(item["travelMm"]),peak(item["speedMps"],3),
                     peak(item["deltaVMps"],3),peak(item["accelerationMps2"]),peak(item["angularDegS"])))
    if rows:
        parts.append('<details open><summary>姿势采样与速度</summary>')
        parts.append(table("关节和标志点峰值",("角色","位置","位移 mm","速度 m/s","速度向量变化 m/s",
                                              "估计加速度 m/s²","角速度 °/s"),rows))
        parts.append('<p>位置取相邻呈现姿势。速度变化使用相邻两个速度向量之差的长度，包含方向反转。'
                     '手掌按掌面坐标系的最短旋转估计，肘部按弯曲角变化估计。没有测量的方向留空。'
                     '头部、关节和衣服的三维位置变化不一定在当前镜头可见。</p></details>')
    if "probes" in data:
        p=data["probes"]
        rows=[(p["samples"],p["gripFrames"],p["unmeasured"],p["otherBodyFrames"],peak(p["minGripGapMm"],3),
               peak(p["maxGripGapMm"],3),peak(p["minTableGapMm"],3),peak(p["bodyTableOverlapMm"],3))]
        parts.append(table("抓取与桌面",("采样帧","持球帧","持球未测","持其他物体","最小手球间隙 mm",
                                    "最大手球间隙 mm","最小手桌间隙 mm","身体桌面重叠 mm"),rows))
        parts.append('<p>手球间隙取右手网格顶点到内建球表面的最小带符号距离，仅在持有该球时纳入抓取统计。'
                     '负数表示有顶点落入表面以内。手桌间隙在桌面水平范围内测量。</p>')
    rows=[]
    for item in data["bodies"]:
        rows.append((item["body"],f'{item["epoch"]} / {item["generation"]}',item["ticks"],peak(item["speedMps"],3),
                     peak(item["deltaVMps"],3),peak(item["angularDegS"]),peak(item["poseAngularDegS"])))
    if rows:
        parts.append(table("刚体发布状态",("物体","代次 / 仿真代","独立步","线速 m/s","速度变化 m/s",
                                       "已报角速 °/s","姿势差估计 °/s"),rows))
        parts.append('<p>线速与角速来自刚体状态。姿势差对四元数取最短弧，采样间隔内超过半圈的旋转会被低估。</p>')
    def reaction(sample,field):
        if sample is None:
            return "—"
        where="未定位" if sample["engineFrame"] is None else anchor(sample["engineFrame"])
        return f'{number(sample[field],4)} · tick {sample["tick"]} → {where}'
    rows=[]
    for item in data["joints"]:
        rows.append((constraint(item),f'{item["epoch"]} / {item["generation"]}',
                     f'{item["observed"]} / {item["samples"]}',item["unmapped"],
                     reaction(item["forcePeak"],"forceN"),reaction(item["torquePeak"],"torqueNm")))
    if rows:
        parts.append(table("固定步约束反力",("约束","代次 / 仿真代","有观测 / 请求","未定位","峰值 N","力矩峰值 N·m"),rows))
        parts.append('<p>箭头指向首次发布该步结果的引擎帧。一个帧可能跨多个物理步。'
                     '估计只覆盖有观测的约束报告，无法当作全部接触力或肌肉用力。</p>')
    shots=data["exposures"]
    if shots:
        rows=[]
        for shot in shots[:24]:
            taps=shot["taps"]
            rows.append((shot["exposureIndex"],anchor(shot["engineFrame"]),number(shot["seconds"],6),
                         len(taps),shot["distinctTicks"],number(shot["sampledSpanMs"],4),number(shot["centroidSeconds"],6),
                         f'{taps[0]["engineFrame"]} → {taps[-1]["engineFrame"]}'))
        parts.append(table(f'摄影时间样本 · {len(rows)} / {len(shots)}',
                           ("编号","锚点","照片 s","子样本","独立物理步","采样跨度 ms","加权时刻 s","子样本帧"),rows))
        parts.append('<p>这里列出实际参与颜色累计的采样跨度。首尾裁切与同一时刻合并会改变有效样本数。'
                     '时钟对应关系可以由日志核对，线性颜色和深度需另用 EXR 参考图检验。</p>')
    return "".join(parts)


def event_details(event):
    names=[]
    motion=event.get("movement",{})
    delta=motion.get("deltaVMps")
    if delta:
        names.append(f'{escape(delta["actor"])} · {delta["landmark"]} 速度变化 {delta["value"]:.3f} m/s')
    if event.get("gripGapMm") is not None:
        names.append(f'呈现时手球间隙 {event["gripGapMm"]:.3f} mm')
    for item in event.get("fixedReactions",()):
        names.append(f'事件步 {constraint(item)} · {item["forceN"]:.3f} N · {item["torqueNm"]:.4f} N·m')
    top=event.get("publishedForcePeak")
    if top and top["tick"]!=event["tick"]:
        names.append(f'本帧内反力峰值 {constraint(top)} · {top["forceN"]:.3f} N · tick {top["tick"]}')
    for sample in event.get("exposureTaps",()):
        names.append(f'曝光 {sample["exposureIndex"]} · 权重 {sample["weight"]:.5f}')
    return names
