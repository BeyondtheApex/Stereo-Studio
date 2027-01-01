"""Check the same recorded work through authored and host-bound public RenderIR."""
import copy
import json
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT=Path(__file__).resolve().parents[2]
HERE=Path(__file__).resolve().parent
NODE,EXE,BASE=map(Path,sys.argv[1:])
BASE.mkdir(parents=True,exist_ok=True)
OUT=Path(tempfile.mkdtemp(prefix='scene-',dir=BASE))
PACKAGE=OUT/'package'
DOC=PACKAGE/'templates.json'
DIRECT=OUT/'direct'
SHADERS=HERE/'template-entries.json'
BUILD=[NODE,ROOT/'authoring/build.mjs','--renderer']
BAKE=[*BUILD,HERE/'Templates.ts','--shaders',SHADERS,'--out',DOC]
VERIFY=[*BUILD,'--verify',DOC]


def run(args,reject=False,reason=''):
    result=subprocess.run(args,cwd=ROOT,capture_output=True,text=True)
    if (result.returncode!=0)!=reject or reason not in result.stdout+result.stderr:
        raise RuntimeError(f'Unexpected status {result.returncode} from {args}\n{result.stdout}{result.stderr}')
    if not reject:
        print(result.stdout,end='')


run(BAKE)
run([*BAKE,'--check'])
run(VERIFY)
# A regular project can store imported assets and computation beside its
# renderer modules. Only the package above owns its whole directory.
shared=DIRECT/'.studio/compute'
shared.mkdir(parents=True)
sentinel=shared/'control.bin'
sentinel.write_bytes(b'preserve')
for name in ('Compute','Stream'):
    run([*BUILD,ROOT/f'tests/gpu/renderer/{name}.ts','--shaders',SHADERS,
         '--out',DIRECT/f'{name}.ir.json'])
    run([*BUILD,'--verify',DIRECT/f'{name}.ir.json'])
if sentinel.read_bytes()!=b'preserve':
    raise ValueError('Ordinary project store was changed')
run([EXE,PACKAGE,DIRECT])
store=PACKAGE/'.studio/renderer'
original=DOC.read_bytes()
module=next(store.glob('*.spv'))
code=module.read_bytes()
for unexpected in (PACKAGE/'manifest.json',store.parent/'extra'):
    unexpected.mkdir()
    try:
        reason='Unexpected scene package data' if unexpected.parent==store.parent else 'Unexpected file in scene package'
        run(VERIFY,True,reason)
        run([EXE,PACKAGE],True,reason)
    finally:
        unexpected.rmdir()
for fault in ('stale','legacy','intermediate','damaged','duplicate','prebound','push','stream','layout'):
    fake={'legacy':PACKAGE,'intermediate':store.parent}.get(fault,store)/'old.spv'
    doc=json.loads(original)
    if fault in ('legacy','stale','intermediate'):
        fake.write_bytes(code)
    elif fault=='damaged':
        module.write_bytes(code[:-4])
    elif fault=='duplicate':
        DOC.write_bytes(original.replace(b'"version": 1',b'"version": 1,"version": 1',1))
    else:
        if fault=='prebound':
            doc['entries']['apply']['args'][0]['view']=dict(index=0,mip=0,first=0,count=76)
        elif fault=='push':
            doc['entries']['apply']['constants'][0]=1
        elif fault=='layout':
            doc['streams']['streamVertex']['stride']=4
        else:
            doc['streams']['apply']=doc['streams']['streamVertex']
        DOC.write_text(json.dumps(doc),encoding='utf8')
    try:
        reason='Unexpected scene package data' if fault=='intermediate' else ''
        run(VERIFY,True,reason)
        run([EXE,PACKAGE],True,reason)
        if reason:
            run([*BAKE,'--check'],True,reason)
            if DOC.read_bytes()!=original or fake.read_bytes()!=code:
                raise ValueError('Template validation changed the input store')
    finally:
        DOC.write_bytes(original)
        fake.unlink(missing_ok=True)
        module.write_bytes(code)
# A second name for the same bytecode is valid. Even aliases which no
# draw selects must agree with the binary, independently of manifest order.
def check_package(data,node_reason=None,native_reason=None):
    payload=json.dumps(data).encode()
    DOC.write_bytes(payload)
    try:
        run(VERIFY,node_reason is not None,node_reason or '')
        run([EXE,PACKAGE],native_reason is not None,native_reason or '')
        if DOC.read_bytes()!=payload or module.read_bytes()!=code:
            raise ValueError('Cold template checks changed the package')
    finally:
        DOC.write_bytes(original)


doc=json.loads(original)
alias=doc['entries']['unusedAlias']=copy.deepcopy(doc['entries']['apply'])
check_package(doc)
alias['args'][0]['name']='unknown'
check_package(doc,'descriptor name','descriptor mismatch')
for fault in ('entry','stage','arg-swap','arg-access','push-size','sampler','comparison','dual-sampler','sampler-access',
              'attribute-location','attribute-type','attribute-width','missing-stream','hidden-field','bad-alias'):
    doc=json.loads(original)
    apply=doc['entries']['apply']
    args=apply['args']
    sampler=doc['entries']['probe']['args'][-1]
    attributes=doc['streams']['streamVertex']['attributes']
    if fault=='entry':
        apply['entry']='anotherKernel'
        why=('SPIR-V stage or entry mismatch','SPIR-V entry mismatch')
    elif fault=='stage':
        apply['stage']='fragment'
        why=('SPIR-V stage or entry mismatch','SPIR-V entry mismatch')
    elif fault=='arg-swap':
        args[0]['binding'],args[1]['binding']=args[1]['binding'],args[0]['binding']
        why=('descriptor name','descriptor mismatch')
    elif fault=='arg-access':
        next(a for a in args if a['access']=='read')['access']='write'
        why=('descriptor access','storage access')
    elif fault=='push-size':
        apply['constants'].append(0)
        why=('push constant range','push constant range')
    elif fault=='sampler':
        sampler['sampler']='unknown-sampler'
        why=('Invalid template binding','')
    elif fault=='comparison':
        sampler['sampler']='linear-clamp'
        why=('sampler comparison mismatch','sampler comparison mismatch')
    elif fault=='dual-sampler':
        sampler['sampling']={'compare':'less-equal'}
        why=('Invalid template binding','invalid sampler descriptor')
    elif fault=='sampler-access':
        del sampler['sampler']
        sampler['access']='sample'
        why=('descriptor access','image view mismatch')
    elif fault=='attribute-location':
        attributes[0]['location']=7
        why=('Template vertex layout mismatch','vertex input type or location')
    elif fault=='attribute-type':
        next(a for a in attributes if a['location']==1)['scalar']='int32'
        why=('vertex input type','vertex input type or location')
    elif fault=='attribute-width':
        next(a for a in attributes if a['location']==0)['lanes']=1
        why=('vertex input type','vertex input type or location')
    elif fault=='missing-stream':
        del doc['streams']['streamVertex']
        why=('Template vertex layout mismatch','needs a vertex stream')
    elif fault=='hidden-field':
        args[0]['hidden']=True
        why=('Invalid template binding','')
    else:
        doc['entries']['bad$alias']=apply
        why=('Invalid template','Invalid entry name')
    check_package(doc,*why)
print('Rejected stale/damaged modules, duplicate keys, bound slots, stale aliases, widths, access and vertex layouts')
