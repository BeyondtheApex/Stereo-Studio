// Exercise reflection and publication directly, including a relocated project.
import assert from 'node:assert/strict'
import fs from 'node:fs'
import path from 'node:path'
import os from 'node:os'
import {fileURLToPath,pathToFileURL} from 'node:url'
import {bindings,reflectStyle,styleSources} from '../../authoring/style.mjs'
import {sceneCompiler} from '../../authoring/build.mjs'
import {digest} from '../../authoring/slang-tools.mjs'

const here=fileURLToPath(new URL('.',import.meta.url))
const root=path.resolve(here,'../..')
for(const folder of [here,path.join(root,'creation/styles'),path.join(root,'authoring/scene')]){
    const manifest=JSON.parse(fs.readFileSync(path.join(folder,'programs.json')))
    assert.equal(bindings(manifest,folder),fs.readFileSync(path.join(folder,'programs.ts'),'utf8').replaceAll('\r\n','\n'))
}
const {bake}=sceneCompiler()
const tmp=fs.mkdtempSync(path.join(os.tmpdir(),'style publication '))
try{
    const src=path.join(tmp,'look.slang'),helper=path.join(tmp,'mix.slangh')
    fs.copyFileSync(path.join(here,'shading.slang'),helper)
    fs.writeFileSync(src,'#include "mix.slangh"\n')
    const files={}
    const [entry]=reflectStyle('look.slang',['mixFinish'],tmp,files)
    assert.deepEqual(Object.keys(files).sort(),['project/look.slang','project/mix.slangh'])
    assert.deepEqual(entry.ref,{source:'look.slang',entry:'mixFinish',stage:'finish',inputs:[],output:'linear',
        reads:[],params:{hue:'float3',strength:'float'}})
    const [poster]=reflectStyle('studio:creation/afterlight.slang',['posterSurface'],tmp)
    assert.equal(poster.ref.params.amber,'Slot3')
    const layer={program:poster.ref,values:{horizon:[1,1,1],zenith:[1,1,1],blue:[1,1,1],tiles:[1,1],
        amber:[1,1,1],sweep:0}}
    const surface={programs:{surface:[layer]},params:[]}
    assert.throws(()=>styleSources(surface,tmp,{},[]),/requires an animation slot/)
    layer.values.amber={slot:'amber',width:1}
    surface.params.push({name:'amber',width:1})
    assert.throws(()=>styleSources(surface,tmp,{},[]),/incompatible parameter slot/)
    const plan={
        version:1,params:[{name:'tint',width:3,keys:[{t:0,value:[.4,.5,.6],ease:'smooth'}]}],
        programs:{finish:{program:entry.ref,values:{hue:{slot:'tint',width:3},strength:.6}}}
    }
    const invalid=(mutate,rx)=>{
        const altered=structuredClone(plan)
        mutate(altered.programs.finish)
        assert.throws(()=>styleSources(altered,tmp,{},[]),rx)
    }
    invalid(p=>p.values.hue.width=2,/incompatible parameter slot/)
    invalid(p=>p.values.hue.slot='oldTint',/incompatible parameter slot/)
    invalid(p=>p.values.hue=[1,0],/requires float3/)
    invalid(p=>p.values.strength=NaN,/requires finite float/)
    invalid(p=>p.values.strength='0.5',/requires finite float/)
    invalid(p=>p.values.unknown=1,/unexpected parameter list/)
    invalid(p=>p.program.params.hue='float2',/stale signature/)
    invalid(p=>p.program.stage='surface',/stale signature/)
    assert.throws(()=>reflectStyle('look.slang',['badFunction'],tmp),/badFunction/)
    assert.throws(()=>reflectStyle('look.slang',['mixFinish','mixFinish'],tmp),/unique style entries/)
    assert.throws(()=>reflectStyle('../look.slang',['mixFinish'],tmp),/outside project/)
    assert.throws(()=>reflectStyle('look.txt',['mixFinish'],tmp),/Invalid shader path/)
    assert.throws(()=>reflectStyle('studio:tests/authoring/bad-slang.slang',['showHands'],tmp),/doesNotCompile/)
    const dest=path.join(tmp,'scene.ir.json')
    const publish=(compile=bake,check=false)=>{
        const out=compile(plan,dest,tmp,check)
        assert.deepEqual(Object.keys(out).sort(),['module','params','version'])
        const dir=path.join(tmp,'.studio','pipelines',out.module)
        const manifest=JSON.parse(fs.readFileSync(path.join(dir,'manifest.json')))
        const encoded=fs.readFileSync(path.join(dir,'templates.json'))
        assert.equal(manifest.templates,digest(encoded))
        const {module,...published}=manifest
        assert.equal(module,out.module)
        assert.equal(module,digest(JSON.stringify(published)))
        const hashes={},stamps={}
        for(const [name,{module:hash}] of Object.entries(JSON.parse(encoded).entries)){
            hashes[name]=hash
            const file=path.join(dir,'.studio/renderer',hash+'.spv')
            assert.equal(digest(fs.readFileSync(file)),hash)
            stamps[name]=fs.statSync(file,{bigint:true}).mtimeNs
        }
        return {module:out.module,hashes,stamps,dir}
    }
    const a=publish()
    plan.params[0].keys[0].value=[.8,.1,.5]
    assert.deepEqual(publish(),a,'changing an animation value rewrote the cache')
    plan.programs.finish.values.strength=.1
    const b=publish()
    assert.notEqual(a.module,b.module)
    assert.deepEqual(Object.keys(a.hashes).filter(k=>a.hashes[k]!==b.hashes[k]),['develop'])
    fs.appendFileSync(helper,'\n// Changed include dependency\n')
    const c=publish()
    assert.deepEqual(c,b,'source comments renamed or rewrote identical output')
    // Run the real cold compiler from a separate copy with a private edit.
    // Changing verification code must invalidate local compilation receipts
    // without renaming the emitted templates or replacing their blob store.
    const mirror=path.join(tmp,'isolated compiler')
    for(const folder of ['authoring','contracts','shaders']){
        fs.cpSync(path.join(root,folder),path.join(mirror,folder),{
            recursive:true,filter:file=>!['.studio','node_modules'].includes(path.basename(file))&&
                !file.endsWith('.ir.json')&&!fs.lstatSync(file).isSymbolicLink()
        })
    }
    const renderer=path.join(mirror,'authoring/renderer-build.mjs')
    fs.appendFileSync(renderer,'\n// Only validation code changed.\n')
    const key=file=>import(pathToFileURL(file)).then(m=>m.rendererCompilerKey)
    assert.notEqual(await key(renderer),await key(path.join(root,'authoring/renderer-build.mjs')))
    const alternate=await import(pathToFileURL(path.join(mirror,'authoring/build.mjs')))
    const cold=alternate.sceneCompiler()
    assert.deepEqual(publish(cold.bake,true),c)
    const doc=path.join(c.dir,'templates.json'),manifest=path.join(c.dir,'manifest.json')
    const before=fs.readFileSync(doc),meta=JSON.parse(fs.readFileSync(manifest))
    fs.appendFileSync(doc,'\n')
    fs.writeFileSync(manifest,JSON.stringify({...meta,templates:digest(fs.readFileSync(doc))}))
    assert.throws(()=>publish(bake,true),/Stale template manifest/)
    assert.throws(()=>publish(cold.bake,true),/Stale template manifest/)
    assert.notDeepEqual(fs.readFileSync(doc),before,'--check repaired a damaged package')
    assert.equal(publish().module,c.module)
    assert.deepEqual(fs.readFileSync(doc),before)
    const source=fs.readFileSync(helper,'utf8')
    fs.writeFileSync(helper,source.replace('lerp(point.color,hue,strength)','point.color + hue * strength'))
    const changed=publish()
    assert.notEqual(changed.module,c.module,'transitive shader dependency was not fingerprinted')
    assert.deepEqual(Object.keys(changed.hashes).filter(k=>changed.hashes[k]!==c.hashes[k]),['develop'])
    fs.copyFileSync(path.join(here,'bad-slang.slang'),helper)
    assert.throws(()=>publish(),/doesNotCompile/)
    assert.equal(digest(fs.readFileSync(path.join(c.dir,'.studio/renderer',c.hashes.develop+'.spv'))),c.hashes.develop)
    console.log('verified signatures, invalid arguments, relative paths and diagnostics')
    console.log('verified cold and warm builds, content identity, specialization, transitive includes and rollback')
}finally{
    fs.rmSync(tmp,{recursive:true,force:true})
}
