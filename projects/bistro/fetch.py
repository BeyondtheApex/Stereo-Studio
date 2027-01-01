"""Acquire the pinned assets and AMD FidelityFX SDK outside the source tree."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import zipfile
from pathlib import Path
import subprocess
from urllib.parse import quote

BISTRO = "2bdb6a410f8ebd475d3737e7c8e038ed2b00b02e"
AMD = "7539ae8b6568ad29ed78a753404351daf3b5cca7"
KIT = "Kits/FidelityFX/"
BLENDER = "blender-4.5.18-windows-x64"
BLENDER_HASH = "a30713554b8fe83e92114d7792a75cbc5204333b6edd886852c82195572a6c34"


def download(url, target):
    target.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(["curl.exe", "-fsSL", "--retry", "4", "--retry-all-errors",
                    "--connect-timeout", "20", "--max-time", "300", url, "-o", target], check=True)


def blender(root):
    """Install only under the benchmark workspace. No changes to PATH or registry."""
    archive=root/(BLENDER+".zip")
    def valid(p):
        if not p.is_file():
            return False
        with p.open("rb") as stream:
            return hashlib.file_digest(stream,"sha256").hexdigest()==BLENDER_HASH
    if not valid(archive):
        tmp=archive.with_suffix(".zip.part")
        download("https://download.blender.org/release/Blender4.5/"+archive.name,tmp)
        if not valid(tmp):
            raise ValueError("Portable Blender ZIP failed SHA-256 verification")
        tmp.replace(archive)
    exe=root/BLENDER/"blender.exe"
    if not exe.exists():
        with zipfile.ZipFile(archive) as package:
            if not all((root/name).resolve().is_relative_to((root/BLENDER).resolve()) for name in package.namelist()):
                raise ValueError("Unexpected Blender archive layout")
            package.extractall(root)
    if not exe.is_file():
        raise ValueError("Missing portable Blender")
    print(exe,flush=True)


def fetch(root, repo, rev, choose, threads):
    destination = root / rev
    index = root / (rev + ".json")
    if not index.exists():
        download(f"https://api.github.com/repos/{repo}/git/trees/{rev}?recursive=1", index)
    tree = json.loads(index.read_bytes())
    if tree["sha"] != rev or tree["truncated"]:
        raise ValueError("wrong or truncated revision")
    files = {item["path"].lower(): item for item in tree["tree"] if item["type"] == "blob"}

    def retrieve(path):
        item = files[path.lower()]
        name = item["path"]
        target = (destination / name).resolve()
        if not target.is_relative_to(destination.resolve()):
            raise ValueError(name)
        prefix = f"blob {item['size']}\0".encode()

        def valid(p):
            if not p.is_file() or p.stat().st_size != item["size"]:
                return False
            sha = hashlib.sha1(prefix)
            with p.open("rb") as stream:
                while block := stream.read(1 << 20):
                    sha.update(block)
            return sha.hexdigest() == item["sha"]

        if not valid(target):
            tmp = target.with_suffix(target.suffix + ".part")
            download(f"https://raw.githubusercontent.com/{repo}/{rev}/{quote(name)}", tmp)
            if not valid(tmp):
                raise ValueError(f"Git blob mismatch for {name}")
            tmp.replace(target)
        with target.open("rb") as stream:
            return name, hashlib.file_digest(stream, "sha256").hexdigest()

    results = {}
    if rev == BISTRO:
        results.update([retrieve("bistro.gltf")])
    names = choose(destination, files)
    with ThreadPoolExecutor(max_workers=threads) as pool:
        for i, (file, digest) in enumerate(pool.map(retrieve, sorted(set(names))), 1):
            results[file] = digest
            if i % 20 == 0:
                print(i, "of", len(names), flush=True)
    (destination / "sha256.json").write_text(json.dumps(results, indent=2) + "\n")
    print(repo, rev, len(results), sum(files[k.lower()]["size"] for k in results), flush=True)


def assets(root, _):
    gltf = json.loads((root / "bistro.gltf").read_bytes())
    textures = [gltf["images"][t["extensions"]["MSFT_texture_dds"]["source"]]["uri"] for t in gltf["textures"]]
    return ["LICENSE", "README.md"] + [b["uri"] for b in gltf["buffers"]] + textures


def sdk(_, files):
    return [v["path"] for v in files.values() if v["path"].startswith(
        (KIT + "api/include/", KIT + "upscalers/include/", KIT + "docs/techniques/super-resolution-upscaler", KIT + "docs/getting-started/", KIT + "docs/techniques/ffx-api")) or
        v["path"] in [KIT + "signedbin/amd_fidelityfx_" + k for k in
                      ["upscaler_dx12.dll"]] or
        v["path"] == "3rdpartynotice.md" or
        "license" in v["path"].lower() and v["path"].count("/") <= 2]


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("root", type=Path)
    p.add_argument("--only", choices=["sdk", "assets", "blender"])
    p.add_argument("--jobs", type=int, default=6)
    args = p.parse_args()
    if args.only == "blender":
        blender(args.root)
    if args.only in (None,"assets"):
        fetch(args.root, "zeux/niagara_bistro", BISTRO, assets, args.jobs)
    if args.only in (None,"sdk"):
        fetch(args.root, "GPUOpen-LibrariesAndSDKs/FidelityFX-SDK", AMD, sdk, args.jobs)
