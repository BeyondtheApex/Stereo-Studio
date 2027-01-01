#!/usr/bin/env node
import {randomUUID} from 'node:crypto'
import fs from 'node:fs'
import path from 'node:path'
import { fileURLToPath } from 'node:url'
import {environment,emitSchema,root,directory,hash} from './environment.mjs'
import {expect,project,projectDomain,compatibility,verifyCompatibility} from './model.mjs'
import {properties} from './properties.mjs'
import {layouts,layout} from './layout.mjs'
import {portableVerifier,sceneHeader} from './gpu.mjs'
import {native} from './native.mjs'
import {wire} from './wire.mjs'
import {clockSettings} from './clock.mjs'
import {texels} from './texels.mjs'
import {publications} from './publications.mjs'
import {authoring} from './authoring.mjs'

export async function generate(m,env) {
    const files={...wire(m),...native(m),...clockSettings(m),...texels(m),...publications(m),...properties(m),...layouts(m),...await authoring(m,env)}
    // Compile each public contract in isolation. Imports and generated types
    // cannot accidentally acquire the application's entire declaration tree.
    const names=new Set(Object.keys(m.defs))
    for(const [domain,root] of [['runtime','RuntimeIR'],['renderer','RendererIR']]){
        const module=projectDomain(await emitSchema(env,directory,domain+'.tsp'),env)
        for(const key of [...Object.keys(module.models),...Object.keys(module.enums)]){
            expect(!names.has(key),'Duplicate native contract type '+key)
            names.add(key)
        }
        const roots=domain==='renderer'?[root,'RenderSession']:[root]
        Object.assign(files,wire(module,roots,root),await authoring(module,env,domain,roots))
    }
    files['src/contracts/generated/SceneEntries.hpp']=sceneHeader()
    return files
}
const lf=s=>s.replaceAll('\r\n','\n')
export function fingerprint(files) {
    const inputs=Object.fromEntries(fs.readdirSync(directory).filter(n=>/\.(tsp|mjs)$|^package(-lock)?\.json$/.test(n))
        .sort().map(name=>['contracts/'+name,hash(lf(fs.readFileSync(path.join(directory,name),'utf8')))]))
    for(const path of ['shaders/entries.json','shaders/native.json'])
        inputs[path]=hash(lf(fs.readFileSync(new URL('../'+path,import.meta.url),'utf8')))
    const outputs=Object.fromEntries(Object.entries(files).map(([p,s])=>[p,hash(lf(s))]))
    return JSON.stringify({inputs,outputs},null,2)+'\n'
}
export function publish(files,check) {
    const changed=[]
    for(const [name,text] of Object.entries(files)) {
        const dest=path.join(root,name)
        const old=fs.existsSync(dest)?lf(fs.readFileSync(dest,'utf8')):undefined
        if(old===lf(text))continue
        changed.push(name)
        if(check)continue
        fs.mkdirSync(path.dirname(dest),{recursive:true})
        const tmp=dest+'.'+randomUUID()+'.tmp'
        try {
            fs.writeFileSync(tmp,lf(text),{flag:'wx'})
            fs.renameSync(tmp,dest)
        } finally { if(fs.existsSync(tmp))fs.unlinkSync(tmp) }
    }
    if(check&&changed.length)throw Error('Stale bindings. Run node contracts/build.mjs\n'+changed.join('\n'))
    return changed.length
}

async function run(flags) {
    expect(!flags.length||(flags.length===1&&['--check','--record-release'].includes(flags[0])),
        'Usage: node contracts/build.mjs [--check|--record-release]')
    const env=environment()
    const model=project(await emitSchema(env),env)
    const release=compatibility(model)
    const base=path.join(directory,'releases')
    const {major,minor}=model.version
    const previous=fs.existsSync(base)?fs.readdirSync(base).filter(n=>n.startsWith(major+'.')&&n.endsWith('.json')):[]
    expect(previous.length||flags.includes('--record-release'),'New major contract requires explicit release review')
    for(const name of previous){
        const prior=JSON.parse(fs.readFileSync(path.join(base,name),'utf8'))
        verifyCompatibility(prior,compatibility(model,prior.version))
    }
    const gpu=layout(model.gpu)
    const abiFile=path.join(base,'gpu-'+gpu.abi.version+'.json')
    const known=fs.existsSync(abiFile)
    if(known){
        const locked=JSON.parse(fs.readFileSync(abiFile,'utf8'))
        expect(locked.digest===gpu.digest&&locked.oldest===gpu.abi.oldest,
            'GPU layout changed without a reviewed ABI version')
    }else expect(flags.includes('--record-release'),'New GPU ABI requires explicit release review')
    const files=await generate(model,env)
    files['contracts/generated/manifest.json']=fingerprint(files)
    const verifier='tools/bundle.py'
    files[verifier]=portableVerifier(fs.readFileSync(path.join(root,verifier),'utf8'),gpu)
    const count=publish(files,flags.includes('--check'))
    if(flags.includes('--record-release')){
        fs.mkdirSync(base,{recursive:true})
        const filename=path.join(base,major+'.'+minor+'.json')
        const fresh=!fs.existsSync(filename)
        expect(fresh||!known,'Release has already been recorded')
        const save=(file,data)=>fs.writeFileSync(file,JSON.stringify(data,null,2)+'\n',{flag:'wx'})
        if(fresh)save(filename,release)
        if(!known)save(abiFile,{digest:gpu.digest,oldest:gpu.abi.oldest})
    }
    console.log('Contract',major+'.'+minor,model.digest,model.fields.length,'properties,',Object.keys(files).length,
        'artifacts,',count,'changed')
}

if(process.argv[1]&&path.resolve(process.argv[1])===fileURLToPath(import.meta.url))
    run(process.argv.slice(2)).catch(e=>{console.error(e);process.exitCode=1})
