"""Exact before/peak/after camera evidence. Never crop a borrowed or unrelated frame."""
from __future__ import annotations

from html import escape
from itertools import zip_longest

from PIL import Image,ImageDraw

import media
import stage
from motion import SIDES,write_table
from projection import crop
from solids import KEY
from turns import LABELS


def turn(peak,pinned=False):
    return dict(kind="turn",actor=peak["actor"],channel=peak["channel"],epoch=peak["epoch"],
                first=peak["previousEngineFrame"],last=peak["engineFrame"],pinned=pinned,
                before=peak["previousEngineFrame"],peak=peak["engineFrame"],after=peak.get("nextEngineFrame"),
                stepDeg=peak["stepDeg"],qualified=peak.get("attentionQualified"),
                ownerChanged=peak.get("ownerChanged"))


def pin_solid(audit,actor,side,section,body,f):
    sample = next((r for r in audit.solids.by_frame.get(f,{}).values() if
                   (r["actor"],r["side"],r["section"],r["body"])==(actor,side,section,body)),None)
    if not sample:
        raise ValueError(f"--inspect-solid: no {actor} {side} {section} sample against body {body} at {f}")
    rows = audit.solids.by_pair[tuple(sample[k] for k in KEY)]
    index = rows.index(sample)
    entry = dict(kind="solid",actor=actor,channel=side,epoch=sample["epoch"],body=body,
                 bodyName=sample["bodyName"],section=section,first=f,last=f,peak=f,gapMm=sample["gapMm"],
                 triangleA=sample["triangleA"],pinned=True,before=None,after=None)
    for i,key in ((index-1,"before"),(index+1,"after")):
        if 0<=i<len(rows):
            other = rows[i]["engineFrame"]
            if audit.adjacent_poses(min(f,other),max(f,other)):
                entry[key] = other
                entry[key+"GapMm"] = rows[i]["gapMm"]
    return entry


def stage_clip(audit,actor,side,section,group,body,f,*,pinned=False,span=None):
    current = actor,side,section,group,body
    row = next((r for r in audit.stage.by_frame.get(f,{}).values()
                if (r["actor"],r["side"],r["section"],r["group"],r["body"])==current),None)
    if not row:
        raise ValueError(f"--inspect-stage: no {actor} {side} {section} sample against {group} {body} at {f}")
    keys = ("actor","epoch","section","group","body","bodyName","instance","instanceName","triangleA",
            "triangleB","crossings","intersections","gapMm","parentSolidGapMm")
    entry = dict(kind="stage",channel=side,first=f,last=f,peak=f,before=None,after=None,pinned=pinned,
                 **{k:row[k] for k in keys if k in row})
    entry.update({k:row[k] for k in stage.EYE_FIELDS if k in row})
    key = tuple(row[k] for k in stage.KEY)
    rows = audit.stage.by_pair[key]
    if span is not None:
        entry.update(first=span["first"],last=span["last"])
        adjacent = [audit.stage.by_frame.get(span[k],{}).get(key) for k in ("before","after")]
    else:
        adjacent = stage.adjacent(audit,rows,rows.index(row))
    for label,r in zip(("before","after"),adjacent):
        if r:
            entry[label] = r["engineFrame"]
            entry[label+"GapMm"] = r["gapMm"]
            entry[label+"Instance"] = r["instance"]
            entry[label+"InstanceName"] = r["instanceName"]
    return entry


def stage_choices(audit,pinned):
    data = audit.report.get("stage",{})
    for span in sorted(data.get("spans",()),key=lambda s:-s["crossings"]):
        key = tuple(span[k] for k in ("actor","side","section","group","body","peak"))
        if key not in pinned:
            yield stage_clip(audit,*key,span=span)
    # One positive control per group. More rows can be selected explicitly.
    used = set()
    for pair in data.get("pairs",()):
        if pair["crossingFrames"] or pair["group"] in used:
            continue
        used.add(pair["group"])
        r = pair["closest"]
        key = tuple(r[k] for k in ("actor","side","section","group","body","engineFrame"))
        if key not in pinned:
            yield stage_clip(audit,*key)


def candidates(audit):
    turns = []
    pinned = set()
    for actor,channel,text in audit.options.inspect_turn or ():
        f = int(text)
        if (actor,channel,f) in pinned:
            continue
        pinned.add((actor,channel,f))
        sample = next((r for (_,name,part),rows in audit.turns.records.items()
                       if name==actor and part==channel for r in rows if r["engineFrame"]==f),None)
        if not sample or sample["stepDeg"] is None:
            raise ValueError(f"--inspect-turn: no comparable {actor} {channel} sample ending at {f}")
        yield turn(sample,True)
    solid_pins = dict.fromkeys((actor,side,part,int(body),int(f)) for actor,side,part,body,f
                              in audit.options.inspect_solid or ())
    for key in solid_pins:
        yield pin_solid(audit,*key)
    stage_pins = dict.fromkeys((actor,side,part,group,int(body),int(f)) for actor,side,part,group,body,f
                              in audit.options.inspect_stage or ())
    for key in stage_pins:
        yield stage_clip(audit,*key,pinned=True)
    for summary in audit.report.get("turns",{}).get("channels",[]):
        peak = summary["peak"]
        if (peak and peak["stepDeg"]>1.e-5 and (peak["actor"],peak["channel"],peak["engineFrame"]) not in pinned):
            turns.append(turn(peak))
    turns.sort(key=lambda entry:-entry["stepDeg"])
    solids = [dict(kind="solid",actor=s["actor"],channel=s["side"],epoch=s["epoch"],body=s["body"],
                   bodyName=s["bodyName"],section=s["section"],first=s["first"],last=s["last"],
                   before=s["before"],peak=s["worst"],after=s["after"],gapMm=s["minGapMm"],triangleA=s["triangleA"],
                   beforeGapMm=s["beforeGapMm"],afterGapMm=s["afterGapMm"])
              for s in audit.report.get("solids",{}).get("spans",[])]
    solids.sort(key=lambda entry:entry["gapMm"])
    for pair in zip_longest(stage_choices(audit,stage_pins),solids,turns):
        for entry in pair:
            if entry:
                yield entry


def witness(audit,entry,f):
    if not audit.views.valid(f):
        return None
    for target in audit.views.landmarks.get(f,()):
        if target.get("actor")!=entry["actor"]:
            continue
        if entry["kind"] in ("solid","stage"):
            if (target["kind"]!=entry["kind"] or target["section"]!=entry["section"]
                    or target.get("group")!=entry.get("group")
                    or target["side"]!=entry["channel"] or target["body"]!=entry["body"]):
                continue
        elif entry["channel"]=="gaze":
            if target["kind"]!="eyes":
                continue
        elif target["kind"]!="palm" or target["side"]!=entry["channel"]:
            continue
        return target.get("raster") or audit.views.measure(audit.views.samples[f],target)
    return None


def panel(audit,out,entry,index,pictures,stereo):
    sides = SIDES if stereo else SIDES[:1]
    peak = witness(audit,entry,entry["peak"])
    if not peak:
        return "no_witness"
    for side in sides:
        status = (target[side]["status"] for target in peak.values())
        entry[side+"Status"] = "/".join(status)
    if not any(target[side]["status"]=="inside" for side in sides for target in peak.values()):
        return "offscreen"
    height = 288+media.HEADER
    sheet = Image.new("RGB",(3*288,len(sides)*height),media.BG)
    samples = {}
    for col,key in enumerate(("before","peak","after")):
        f = entry[key]
        photo = entry[key+"Image"]
        positions = peak if key=="peak" else (witness(audit,entry,f) if photo is not None else None)
        if not positions:
            for i in range(len(sides)):
                ImageDraw.Draw(sheet).text((col*288+8,i*height+5),f"{key} - no exact sample",
                                          font=media.font(),fill=media.ALERT)
            continue
        images = pictures(photo)
        integrated = audit.images[photo].shutter is not None
        sample = dict(engineFrame=f,imageFrame=photo,anchorOnly=integrated,boxes={},points=positions)
        for i,side in enumerate(sides):
            positions_eye = {name[-1]:target[side] for name,target in positions.items()}
            tile,bounds = crop(images[i],side,positions_eye)
            if bounds is not None:
                sample["boxes"][side] = bounds
                draw = ImageDraw.Draw(tile)
                draw.rectangle((0,0,287,media.HEADER-1),fill=media.BG)
                text = f'{side[0].upper()}   #{f}   f{photo:06d}' + ('   integrated' if integrated else '')
                draw.text((7,4),text,fill=media.ACCENT if key=="peak" else media.FG,font=media.font())
            sheet.paste(tile,(288*col,i*height))
        samples[key] = sample
    if samples.get("peak",{}).get("boxes"):
        name = f"clip-{index:02d}.png"
        sheet.save(out/name,compress_level=2)
        entry.update(file=name,raster=samples)
        return "saved"
    return "missing_eye"


def export(audit,out,pictures,stereo):
    if audit.clips is None:
        return
    clips = audit.clips
    used = 0
    for entry in clips:
        for key in ("before","peak","after"):
            f = entry[key]
            entry[key+"Image"] = audit.image_id(f) if f is not None else None
            entry[key+"Seconds"] = audit.frames.get(f,{}).get("time")
        if entry["peakImage"] is None:
            entry["detail"] = "no_image"
        elif not audit.views:
            entry["detail"] = "no_views"
        elif not audit.views.valid(entry["peak"]):
            entry["detail"] = "invalid_view"
        elif used>=audit.options.motion_keys:
            entry["detail"] = "limit"
        else:
            entry["detail"] = panel(audit,out,entry,used,pictures,stereo)
            used += entry["detail"]=="saved"
    fields = ("kind actor channel epoch section body bodyName first last before peak after beforeImage peakImage "
              "afterImage beforeSeconds peakSeconds afterSeconds stepDeg qualified ownerChanged beforeGapMm gapMm afterGapMm triangleA "
              "pinned leftStatus rightStatus detail file").split()
    if audit.stage:
        fields += ("group instance instanceName triangleB intersections crossings parentSolidGapMm "
                   "beforeInstance beforeInstanceName afterInstance afterInstanceName").split()
        fields += stage.EYE_FIELDS
    audit.report["clips"] = clips
    write_table(out,"review-clips.csv",fields,clips)


def section(data):
    visual = [entry for entry in data if "file" in entry]
    if not visual:
        return ""
    parts = ['<h3>重点片段</h3><p>中列为峰值或指定复测位置。前后两列取相邻观察。自动选取的穿入取负间隙区间外紧邻的样本。'
             '每格按自身投影点居中，双眼分行。只有对应帧存在时才裁图。视线局部取双眼中心，无法直接判断瞳孔朝向。'
             '合成曝光的定位仍取锚点，编号以 # 表示引擎帧、f 表示图片。</p>']
    for entry in visual:
        title = escape(entry["actor"])+" "
        if entry["kind"]=="turn":
            title += f'{LABELS[entry["channel"]]} {entry["stepDeg"]:.2f}°'
        elif entry["kind"]=="stage":
            title = (stage.caption(dict(entry,side=entry["channel"]))+f' · 组内横穿 {entry["crossings"]} 对 · '
                     +stage.witness(entry)+f' · {entry["gapMm"]:.4f} mm')
            if all(entry.get(s+p+"ZStatus")=="nearer" for s in SIDES for p in "AB"):
                title += " · 两眼见证点前方都有更近表面"
            if any(entry.get(k+"Instance",entry["instance"])!=entry["instance"] for k in ("before","after")):
                title += " · 相邻见证实例变化"
        else:
            side = "左" if entry["channel"]=="left" else "右"
            part = "手" if entry["section"]=="hand" else "前臂"
            title += f'{side}{part} ↔ {escape(entry["bodyName"])} {entry["gapMm"]:.3f} mm'
        name = entry["file"]
        prefix = "指定复测" if entry.get("pinned") else "峰值"
        if entry["kind"]=="stage" and not entry["crossings"] and not entry.get("pinned"):
            prefix = "最近点"
        parts.append(f'<details open><summary>{prefix} #{entry["peak"]}　{title}</summary><a href="{name}">'
                     f'<img src="{name}" alt="前后双目局部" loading="lazy"></a></details>')
    return "".join(parts)
