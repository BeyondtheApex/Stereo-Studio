"""Offline compiler and native hot-path contracts. Uses real stereo GPU output."""
from pathlib import Path
import argparse, csv, json, os, subprocess, tempfile

root = Path(__file__).resolve().parents[2]
work = Path(os.environ.get('FRAME_WORK', root.parent/'engine-work'))
parser = argparse.ArgumentParser()
parser.add_argument('--studio',type=Path,default=work/'build/studio/bin/studio.exe')
parser.add_argument('--keep',type=Path)
args = parser.parse_args()
exe = args.studio.resolve()
work.mkdir(parents=True,exist_ok=True)
def run(*argv,reject=None):
    result = subprocess.run(argv,cwd=root,encoding='utf8',errors='replace',capture_output=True,timeout=120)
    output = result.stdout + result.stderr
    if reject:
        if result.returncode==0 or reject not in output:
            raise AssertionError('Expected '+reject+'\n'+output)
    elif result.returncode!=0:
        raise AssertionError(output)
    if argv[0]==exe and not reject and 'Vulkan errors=0 warnings=0' not in output:
        raise AssertionError(output)
    return output

def render(folder,ir,name,*extra,frames=21,reject=None):
    return run(exe,'--headless','--validate','--size','384x216','--fps','10','--frames',str(frames),
        '--program',ir,'--sequence',folder/name,'--metrics',folder/(name+'.csv'),*extra,reject=reject)

def check(folder):
    dest=folder/'work.ir.json'
    good='tests/authoring/shading.ts'
    author=['node','authoring/build.mjs','--out',dest]
    run(*author,good)
    original=dest.read_bytes()
    program=json.loads(original)
    module=program['shading']['module']
    bundle=dest.parent/'.studio'/'pipelines'/module
    entries=json.loads((bundle/'templates.json').read_bytes())['entries']
    assert set(entries)==set(json.loads((root/'shaders/entries.json').read_bytes()))
    assert not list(bundle.glob('*.spv'))
    blobs=bundle/'.studio/renderer'
    assert {p.stem for p in blobs.glob('*.spv')}=={v['module'] for v in entries.values()}
    assert set(program['shading']) <= {'module', 'params', 'filters', 'version'}
    run(*author,'tests/authoring/bad-slang.ts',reject='doesNotCompile')
    assert dest.read_bytes()==original
    print('Slang error kept previous publication')
    # The two content digests in a saved module routinely push the Windows
    # path beyond 260 characters in a normal checkout. Reopen that exact copy.
    save=folder/'portable'/('long-path-'*8)/'scene.ir.json'
    render(folder,dest,'regular','--save-program',save)
    log=render(folder,save,'fast','--exact','--capture',folder/'take','--photo-hz','30')
    assert 'photos submitted=61 written=61 dropped=0 failed=0' in log
    a=sorted((folder/'regular').glob('*.png'))
    assert len(a)==42
    assert all(p.read_bytes()==(folder/'fast'/p.name).read_bytes() for p in a)
    rows=list(csv.DictReader((folder/'fast.csv').open()))
    assert len(rows)==61 and sum(int(r['presented']) for r in rows)==21
    assert all(int(r['tick'])==i*4 for i,r in enumerate(rows))
    print('Saved program reopens. At 3x photographic frequency all 42 eye images still match')
    program['shading']['params'][1]['keys'][0]['value'][0]=0
    dest.write_text(json.dumps(program),encoding='utf8')
    render(folder,dest,'modified',frames=1)
    assert a[0].read_bytes()!=(folder/'modified'/a[0].name).read_bytes()
    program['shading']['params'][0]['name']='mismatch'
    dest.write_text(json.dumps(program),encoding='utf8')
    render(folder,dest,'layout',frames=1,reject='parameter layout mismatch')
    dest.write_bytes(original)
    manifest=bundle/'manifest.json'
    contents=json.loads(manifest.read_bytes())
    layout=json.loads((root/'contracts/generated/gpu.json').read_bytes())
    assert contents['gpuLayout']==layout['digest']
    contents['gpuLayout']='0'*64
    manifest.write_text(json.dumps(contents),encoding='utf8')
    render(folder,dest,'wrong-gpu-layout',frames=1,reject='GPU layout differs')
    del contents['gpuLayout']  # Earlier ABI-3 bundles do not have a digest.
    assert contents['rendererABI']==4
    contents['rendererABI']=3
    manifest.write_text(json.dumps(contents),encoding='utf8')
    render(folder,dest,'compatible',frames=1)
    for i,value in enumerate((2,5,3.5)):
        contents['rendererABI']=value
        manifest.write_text(json.dumps(contents),encoding='utf8')
        render(folder,dest,'stale-'+str(i),frames=1,reject='Stale shader ABI')
    contents.pop('rendererABI')
    manifest.write_text(json.dumps(contents),encoding='utf8')
    render(folder,dest,'abi',frames=1,reject='Stale shader ABI')
    run(*author,good)
    damaged=blobs/(entries['develop']['module']+'.spv')
    data=bytearray(damaged.read_bytes())
    data[-1]^=1
    damaged.write_bytes(data)
    render(folder,dest,'corrupt',frames=1,reject='Damaged shader module')
    run(*author,good)
    render(folder,dest,'healed',frames=1)
    assert a[0].read_bytes()==(folder/'healed'/a[0].name).read_bytes()
    print('Native uniform override, ABI rejection and binary cache recovery passed')
if args.keep:
    args.keep=args.keep.resolve()
    args.keep.mkdir(exist_ok=False,parents=True)
    check(args.keep)
else:
    with tempfile.TemporaryDirectory(prefix='shader-test-',dir=work) as tmp:
        check(Path(tmp))
