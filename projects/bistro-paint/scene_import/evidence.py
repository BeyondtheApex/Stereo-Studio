"""Offline comparisons read only saved RGB frames, never renderer inputs."""
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

from compare import lab
import project
from scene_import.scene import save


# Measurement boxes for the saved 16:9 views, in 1280 x 720 coordinates.
REGIONS={
    "coffee":{"entry":(501,329,790,513),"sign":(951,84,1114,212),
              "seating":(613,420,1009,641),"eaves":(421,246,674,337)},
    "shop":{"sign":(785,145,927,292),"shelves":(540,310,911,536),"canopy":(484,240,747,310)},
    "ramen":{"sign":(603,182,951,315),"interior":(501,310,899,493)},
    "club":{"sign":(490,83,942,288)}
}


def regions(image, name):
    w,h=image.size
    report={}
    for label,(x0,y0,x1,y1) in REGIONS.get(name,{}).items():
        bounds=(round(w*x0/1280),round(h*y0/720),round(w*x1/1280),round(h*y1/720))
        rgb=np.asarray(image.crop(bounds).convert("RGB"))
        y=rgb@np.array([.2126,.7152,.0722])
        L,a,b=np.moveaxis(lab(rgb),-1,0)
        report[label]=dict(bounds=bounds,YprimeP50P95=np.percentile(y,[50,95]).round(2).tolist(),
             over248pct=round(float((y>248).mean()*100),3),
             LabMedian=np.median(np.stack((L,a,b),-1),axis=(0,1)).round(2).tolist(),
             Lspread=round(float(L.std()),2))
    return report


def lighting_report(root, tag, names):
    pairs={}
    unchanged=[]
    for name in names:
        days=[root/"day/runs"/f"{version}-{name}"/"47-image.png" for version in ("street01",tag)]
        if all(f.exists() for f in days) and project.digest(days[0])==project.digest(days[1]):
            unchanged.append(name)
        if name not in REGIONS:
            continue
        pairs[name]={}
        for version in ("street01",tag):
            folder=root/"night/runs"/f"{version}-{name}"
            with Image.open(folder/"47-image.png") as image:
                pairs[name][version]=regions(image,name)
    save(root/"review/night-evidence.json",dict(
         baseline="street01",current=tag,dayPngIdentical=unchanged,
         Yprime="0.2126R + 0.7152G + 0.0722B on sRGB code values 0..255",
         Lab="D65 2 degree",regions=pairs))


def room_sheet(dest, data, thumbnail):
    sheet=Image.new("RGB",(1244,782),"#111921")
    draw=ImageDraw.Draw(sheet)
    path=Path("C:/Windows/Fonts/msyhbd.ttc")
    font=ImageFont.truetype(str(path),19) if path.is_file() else ImageFont.load_default()
    for j,(key,text) in enumerate([("front","正门与檐下"),("side","从路口看侧窗"),
                                   ("glass","透过侧窗看店内"),("room","进入店内看吧台")]):
        x,y=j%2*624,j//2*392
        draw.text((x+12,y+6),text,fill="#f9dbac",font=font)
        with Image.open(dest/data[key]["night"]) as src:
            sheet.paste(src.convert("RGB").resize((620,349),Image.Resampling.LANCZOS),(x,y+37))
    thumbnail(sheet,dest/"coffee-interior.jpg",92)


def edge_luma(rgb):
    x=np.asarray(rgb,dtype="f4")
    return x[:,:,0]*.2126+x[:,:,1]*.7152+x[:,:,2]*.0722


def narrow_dips(y):
    """How far below both sides is a pixel? Ignore one-sided transitions."""
    core=y[2:-2,2:-2]
    out=np.zeros_like(core)
    for a,b in ((y[2:-2,:-4],y[2:-2,4:]),(y[:-4,2:-2],y[4:,2:-2]),
                (y[:-4,:-4],y[4:,4:]),(y[:-4,4:],y[4:,:-4])):
        np.maximum(out,np.minimum(a,b)-core,out=out)
    return out


def compare_edges(before, after):
    a,b=edge_luma(before),edge_luma(after)
    bright=a>165
    def describe(y):
        dips=narrow_dips(y)
        fraction=np.mean((dips>=7)&(y[2:-2,2:-2]<40))
        return dict(median=round(float(np.median(y)),3),
                    dip95=round(float(np.percentile(dips,95)),3),
                    darkLinePct=round(float(100*fraction),3))
    return dict(before=describe(a),after=describe(b),
                brightMeanAbs=round(float(abs(b[bright]-a[bright]).mean()),4) if bright.any() else None)


def edge_report(dest,pairs,thumbnail):
    # Correspondences are validated by the gallery before use. Coordinates
    # describe review crops only, they never become runtime parameters.
    patches={"glass":(276,439),"room":(376,252),"shop":(840,492)}
    sheet=Image.new("RGB",(1142,700),"#17222c")
    draw=ImageDraw.Draw(sheet)
    path=Path("C:/Windows/Fonts/msyhbd.ttc")
    font=ImageFont.truetype(str(path),17) if path.is_file() else ImageFont.load_default()
    for i,label in enumerate(("调整前","调整后")):
        draw.text((573*i+8,5),label,font=font,fill="#f0d0ab")
    stats={"description":"Display luma, 0..255. Dip = largest positive difference below BOTH neighbours 2 px away along 4 axes. darkLinePct counts centres below 40 with dip >= 7. brightMeanAbs uses baseline Y' > 165."}
    for mode,group in pairs.items():
        stats[mode]={}
        for key,item in group.items():
            with Image.open(dest/item["day"]) as left, Image.open(dest/item["night"]) as right:
                stats[mode][key]=compare_edges(left,right)
                if mode=="night" and key in patches:
                    x,y=patches[key]
                    box=(x,y,x+569,y+219)
                    a,b=(f.crop(box).convert("RGB") for f in (left,right))
                    row=list(patches).index(key)
                    sheet.paste(a,(0,35+row*223))
                    sheet.paste(b,(573,35+row*223))
                    stats[mode][key]["patch"]=dict(bounds=box,**compare_edges(a,b))
    save(dest/"edge-evidence.json",stats)
    if set(patches)<=pairs["night"].keys():
        thumbnail(sheet,dest/"edge-changes.jpg",95)
