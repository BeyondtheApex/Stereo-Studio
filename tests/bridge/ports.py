"""Exercise generated C++ ports against real default and customized scene stores."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT=Path(__file__).resolve().parents[2]
NODE,EXE,BASE=map(Path,sys.argv[1:])
BASE.mkdir(parents=True,exist_ok=True)
BUILD=[NODE,ROOT/'authoring/build.mjs']


def run(*command):
    subprocess.run(command,cwd=ROOT,check=True,timeout=90)


def verify(folder):
    entries=json.loads((folder/'templates.json').read_bytes())['entries']
    if 'filter_ports' in entries:
        raise ValueError('The private reflection probe was packaged')
    run(EXE,'--ports',folder,*entries)
    return entries


with tempfile.TemporaryDirectory(prefix='ports-',dir=BASE) as tmp:
    output=Path(tmp)
    run(*BUILD,'--scene-ports','--check')
    run(*BUILD,'--scene-default',output/'stock')
    default=verify(output/'stock')
    if set(default)!=set().union(*(json.loads((ROOT/'shaders'/name).read_bytes())
                                 for name in ('entries.json','native.json'))):
        raise ValueError('Missing or unexpected production aliases')
    filters=[]
    stores=[]
    for name in ('filters','shading'):
        program=output/(name+'.ir.json')
        run(*BUILD,ROOT/'tests/authoring'/(name+'.ts'),'--out',program)
        module=json.loads(program.read_bytes())['shading']['module']
        store=output/'.studio/pipelines'/module
        stores.append(store/'templates.json')
        shaders=verify(store)
        filters.extend(s for alias,s in shaders.items() if alias.startswith('filter_'))
    live=[{a['name'] for a in s['args']} for s in filters]
    if not (any({'passA','passB','passC'}<=args for args in live)
            and any(not args.intersection({'passA','passB','passC'}) for args in live)
            and any(s['constants'] for s in filters) and any(not s['constants'] for s in filters)):
        raise ValueError('Missing full or optimized filter coverage')
    run(NODE,ROOT/'tests/bridge/ports.mjs',output/'stock/templates.json',*stores)
