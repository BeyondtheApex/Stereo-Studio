// Exercise include resolution independently of TS and of the GPU driver.
import assert from 'node:assert/strict'
import fs from 'node:fs'
import os from 'node:os'
import path from 'node:path'
import {computeCompiler} from '../../../authoring/compute.mjs'
import {shaderPackage} from '../../../authoring/renderer-build.mjs'

const work=fs.mkdtempSync(path.join(os.tmpdir(),'studio-manifest-'))
const root=path.join(work,'project.json')
const middle=path.join(work,'collection.json')
const nested=path.join(work,'library')
const sheet=path.join(nested,'entries.json')
const src=path.join(nested,'paint.slang')
const render=new URL('./Shapes.slang',import.meta.url)
const source=fs.readFileSync(render,'utf8')
const write=(p,data)=>fs.writeFileSync(p,JSON.stringify(data))
const entry={file:'paint.slang',entry:'invert',stage:'fragment'}
const rootSpec={$include:['collection.json']}
const middleSpec={$include:['library/entries.json']}
const compile=()=>{
    shaderPackage({manifest:root,work,stage:work})
    return fs.readFileSync(path.join(work,'shaders.ts'),'utf8')
}
const rejected=(...terms)=>assert.throws(compile,e=>terms.every(t=>e.message.includes(t)))
try{
    fs.mkdirSync(nested)
    write(root,rootSpec)
    write(middle,middleSpec)
    write(sheet,{paint:entry})
    fs.writeFileSync(src,source)
    const initial=compile()
    assert.match(initial,/export const paint=/)
    assert.match(initial,/"entry":"invert"/)
    assert.equal(compile(),initial)
    fs.writeFileSync(src,source.replace('1-fetch','.375-fetch'))
    assert.notEqual(compile(),initial)
    fs.writeFileSync(src,source)
    assert.equal(compile(),initial)
    write(sheet,{paint:{...entry,entry:'solid'}})
    assert.match(compile(),/"entry":"solid"/)
    write(sheet,{paint:{...entry,file:'absent.slang'}})
    rejected('project.json','collection.json','entries.json','paint','absent.slang')
    write(sheet,{$include:['../collection.json']})
    rejected('Cyclic shader manifest','project.json','entries.json','collection.json')
    write(sheet,{paint:entry})
    write(root,{...rootSpec,paint:entry})
    rejected('Duplicate shader alias paint','project.json','entries.json')
    write(root,{$include:['library/entries.json','collection.json']})
    rejected('Duplicate shader alias paint','collection.json','entries.json')
    write(root,rootSpec)
    fs.writeFileSync(sheet,'{"paint":{}, "pa\\u0069nt":{}}')
    rejected('Duplicate shader alias paint','project.json','entries.json')
    write(sheet,{$include:'entry.json'})
    rejected('$include array','entries.json')
    write(sheet,{$include:[root]})
    rejected('relative paths','entries.json')
    write(sheet,{$include:['missing.json']})
    rejected('entries.json','missing.json')
    fs.writeFileSync(sheet,'{')
    rejected('project.json','entries.json')
    write(sheet,{paint:entry})
    assert.equal(compile(),initial)
    const writer={file:'numbers.slang',stage:'compute',entry:'apply'}
    fs.copyFileSync(new URL('./Numbers.slang',import.meta.url),path.join(nested,writer.file))
    write(sheet,{paint:{...entry,updates:['discardedGuide']}})
    rejected('retained writable port paint.discardedGuide')
    write(sheet,{paint:{...writer,updates:['values']}})
    rejected('retained writable port paint.values')
    for(const bad of [null,'result',[0],{}]){
        write(sheet,{paint:{...writer,updates:bad}})
        rejected('updates array')
    }
    write(sheet,{paint:{...writer,updates:['result','result']}})
    rejected('Duplicate update port')
    write(sheet,{paint:writer})
    const before=compile()
    assert.match(before,/"access":"write"/)
    write(sheet,{paint:{...writer,updates:['result']}})
    const patch=compile()
    assert.equal(patch,before.replace('"access":"write"','"access":"update"'))
    write(sheet,{paint:writer})
    assert.equal(compile(),before)
    const invalid='Unbaked.slang'
    fs.copyFileSync(new URL('./'+invalid,import.meta.url),path.join(nested,invalid))
    write(sheet,{paint:{...writer,file:invalid}})
    rejected('shader specializations must be baked')
    assert.equal(fs.readFileSync(path.join(work,'shaders.ts'),'utf8'),before)
    const compute=computeCompiler(work,nested)
    assert.throws(()=>compute.compile('paint',{entry:'apply',file:invalid}),/shader specializations must be baked/)
    write(sheet,{paint:writer})
    assert.equal(compile(),before)
    console.log('Relative manifests, duplicate aliases, include cycles, dependency invalidation and diagnostics passed')
}finally{
    fs.rmSync(work,{recursive:true,force:true})
}
