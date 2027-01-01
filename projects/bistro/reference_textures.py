"""Decode the pinned DDS mip zero for Cycles without recolouring BC7 data."""
from concurrent.futures import ThreadPoolExecutor
import argparse
from pathlib import Path
import json
from PIL import Image
from fetch import BISTRO

def unpack(root):
    scene = json.loads((root/"scene/scene.json").read_bytes())
    target = root/"reference"/"textures"
    target.mkdir(exist_ok=True,parents=True)
    def write(item):
        i,t=item
        dest=target/f"{i}.png"
        if dest.exists() and dest.stat().st_size:
            return
        with Image.open(root/BISTRO/t["uri"]) as src:
            if src.size!=(t["width"],t["height"]) or src.mode!="RGBA":
                raise ValueError(t["uri"])
            tmp=dest.with_suffix(".part")
            src.save(tmp,format="PNG",compress_level=1)
            tmp.replace(dest)
    with ThreadPoolExecutor(max_workers=5) as pool:
        for i,_ in enumerate(pool.map(write,enumerate(scene["textures"])),1):
            if i%50==0:print(i,flush=True)
    print("BC7 mip 0",len(list(target.glob("*.png"))),flush=True)

if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root",type=Path)
    unpack(parser.parse_args().root)
