"""Compact offline presentation of tracked camera subjects."""
from html import escape


def section(motion,table,anchor,peak,number):
    rows = []
    for key,title in (("targetPoseReads","位姿读取次数"),("targetHostBytes","主机读取字节数")):
        value = motion["timing"].get(key)
        if value:
            rows.append((title,value["observed"],value["nonzero"],value["total"],peak(value["peak"],0)))
    result = table("编排目标读取量",("测量","有记录的绘制","非零次数","总和","单次峰值"),rows)
    data = motion.get("targets")
    if not data:
        return result
    summary,people,depth,spans,paint = [],[],[],[],[]
    labels = dict(left="左眼",right="右眼")
    states = dict(inside="完整",partial="部分",outside="画外",near="近裁剪",far="远裁剪",
                  behind="相机后方",clipped="深度裁剪")
    names = {}
    for item in data["points"]:
        marker = item["marker"]
        name = "球道具" if item["radiusM"] else (
            f'点 {marker} · 刚体 {item["body"]} · ' + ("体轴" if item["space"]=="body" else "世界轴"))
        if item["epoch"] is not None:
            name += f' · 版本 {item["epoch"]}'
        if item["generation"] is not None:
            name += f' · 仿真代次 {item["generation"]}'
        names[marker,item["epoch"],item["generation"]] = name
        for side,label in labels.items():
            info = item.get(side)
            if not info:
                continue
            p = info["presented"]
            status = p["status"]
            summary.append((name,label,p["samples"],status.get("inside",0),status.get("partial",0),
                            p["samples"]-p["inView"]-status.get("clipped",0),status.get("clipped",0),
                            number(p["meanCoverage"],4),peak(info["minMargin"]),peak(info["peakFocusGap"]),
                            p["beyondFocus"] if data["focusToleranceMm"] is not None else "—"))
            if info["minSupport"]:
                depth.append((name,label,info["minSupport"]["samples"],peak(info["minSupport"],4),
                              peak(info["maxForeground"],4)))
            if info["minChanged"]:
                paint.append((name,label,info["minChanged"]["samples"],peak(info["minChanged"],4),
                              info["foregroundWithRGB"]))
        for actor in item["actors"]:
            people.append((name,escape(actor["name"]),actor["samples"],peak(actor["minAttentionTarget"],4),
                           peak(actor["leftPalm"],4),peak(actor["leftGoal"],4),
                           peak(actor["rightPalm"],4),peak(actor["rightGoal"],4)))
    for r in data["spans"][:200]:
        name = names[r["marker"],r["epoch"],r["generation"]]
        spans.append((name,labels[r["side"]],anchor(r["first"]),anchor(r["last"]),r["presented"],
                      states[r["status"]],{True:"超出",False:"满足",None:"—"}[r["beyondFocus"]]))
    result += table("目标与画幅",("对象","视图","展示帧","完整","部分","画外","裁剪待定",
                               "平均覆盖","最小边距 px","最大焦面间隔 mm","超差帧"),summary)
    if summary:
        result += ('<p>覆盖按各眼视锥计算，点取 0 或 1，球取透视椭圆落入画面的面积比例。'
                   '球穿越深度裁剪面时不估算覆盖。计数和平均值仅统计展示帧，极值包含有效离屏绘制。'
                   '负边距表示超出画幅。焦面间隔取点至焦面的轴向距离，球体扣除半径，不能据此判断成像清晰度。')
        if data["focusToleranceMm"] is not None:
            result += f'画内目标焦面容差为 {data["focusToleranceMm"]:g} mm。'
        result += '</p>'
    result += table("球面深度证据",("对象","视图","有射线的锚点","最小相符比例","最大前景比例"),depth)
    if depth:
        result += ('<p>在锚点的画内球面射线上核对 EXR。相符和前景分别计数，边缘、无效与更远深度另列在表格文件。'
                   '前景可以挡住镜头内的道具。多重采样时前景深度和背景颜色可能落在同一像素。'
                   '单个 Z 通道无法确定遮挡物或整次曝光的可见性。</p>')
    if paint:
        result += table("瞬时球色对照",("对象","视图","有射线的锚点","最小颜色变化比例","前景深度且变色的采样数"),paint)
        result += ('<p>对照照片的深度逐位一致。变色比例仅指投影内对应射线的线性 RGB 值有变化，'
                   '要求两段仅改变球体着色。色彩相近或保留相同的纹饰可能导致低估。</p>')
    result += table("目标与演员最近距离（mm）",("对象","角色","样本","注意力目标","左掌","左手目标","右掌","右手目标"),people)
    if people:
        result += '<p>取同帧最小空间距离。注意力目标需权重大于零，手部目标需权重为一。位置重合不说明动作控制权或接触。</p>'
    if spans:
        result += table(f'取景与焦面区间 · {len(spans)} / {len(data["spans"])}',
                        ("对象","视图","起始","结束","展示帧","视锥","焦面"),spans)
    return result
