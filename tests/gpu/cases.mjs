// Bake each variation through the public SDK and CLI. Keep intermediate IR
// out of the source tree. None of this process runs in the player.
import assert from 'node:assert/strict'
import fs from 'node:fs'
import path from 'node:path'
import {fileURLToPath} from 'node:url'
import {execFileSync} from 'node:child_process'

const root=fileURLToPath(new URL('../../',import.meta.url))
const dest=path.resolve(process.argv[2])
fs.mkdirSync(dest,{recursive:true})
function bake(name,source='Views',base=dest,variant=name){
    const key=path.join(base,name+'.txt')
    const file=path.join(base,name+'.ir.json')
    fs.writeFileSync(key,variant)
    execFileSync(process.execPath,['authoring/build.mjs','tests/gpu/'+source+'.ts','--asset','case='+key,'--out',file],
        {cwd:root,windowsHide:true,stdio:'inherit'})
    const scene=JSON.parse(fs.readFileSync(file,'utf8'))
    assert.equal(scene.views,undefined)
    assert.equal(scene.outputs.version,1)
    return scene
}
for(const [left,center] of [['mirror','tripod'],['xr-mirror','xr-tripod'],['window-left','window-tripod'],['shutter-left','shutter-tripod'],['scheduled-left','scheduled-tripod']]){
    const a=bake(left),b=bake(center)
    assert.equal(a.outputs.bindings.at(-1).target,'desktop')
    assert.equal(b.outputs.bindings.at(-1).target,'desktop')
    assert.equal(a.outputs.bindings.pop().view,'left')
    assert.equal(b.outputs.bindings.pop().view,'center')
    assert.deepEqual(a,b,'Only the desktop binding may change')
}
const dual=bake('window-pair').outputs
assert.deepEqual(dual.targets.map(x=>x.name),['pair','orbit','desktop','auxiliary'])
assert.deepEqual(dual.bindings.slice(-2).map(x=>[x.target,x.pipeline,x.view]),
    [['desktop','head','left'],['auxiliary','tripod','center']])
for(const name of ['split','odd','reorder','reversed','different','native','extra','mono','sensor','encoder','camera-only','camera-fixed','camera-progressive','camera-event','camera-sustained'])bake(name)

for(const group of ['auto','disabled','strict']){
    const folder=path.join(dest,'camera-'+group)
    fs.mkdirSync(folder,{recursive:true})
    const plan=bake('camera-only','Views',folder,'camera-'+group).outputs
    assert.equal(plan.pipelines[1].grouping,group)
    assert.equal(plan.targets.at(-1).layers,2)
}

for(const name of ['base','live','reverse','mono'])bake('material-'+name,'Materials')
for(const name of ['base','tone','mixed','all','second','filter-none','filter-all','filter-one'])bake('algorithm-'+name,'Algorithms')

if(process.argv[3]==='--without-solver'){
    const visual=path.join(dest,'visual')
    fs.mkdirSync(visual,{recursive:true})
    for(const name of process.argv.slice(4)){
        assert(/^[a-z-]+$/.test(name)&&fs.existsSync(path.join(dest,name+'.ir.json')))
        bake(name,'../runtime/visual/Views',visual)
    }
}
