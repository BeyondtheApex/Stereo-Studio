// Application adapter for the same cold compiler used by standalone RenderIR.
// Each published directory owns a closed set of reflected templates and blobs.
import fs from 'node:fs'
import path from 'node:path'
import {randomUUID} from 'node:crypto'
import {fileURLToPath} from 'node:url'
import {command,digest} from './slang-tools.mjs'
import {readDocument} from './domain.mjs'
import {atomic,declarations,rendererCompilerKey,shaderPackage} from './renderer-build.mjs'
import {styleSources} from './style.mjs'
import {scenePorts} from './scene-ports.mjs'

const root=path.dirname(fileURLToPath(new URL('../shaders/entries.json',import.meta.url)))
const read=file=>fs.readFileSync(path.resolve(root,file),'utf8').replaceAll('\r\n','\n')
const layout=JSON.parse(read('../contracts/generated/gpu.json'))
const rendererABI=layout.abi.version
// Implementation changes invalidate local build receipts, never the names
// of otherwise identical packages delivered to the player.
const adapter=digest(JSON.stringify(['shaders.mjs','style.mjs','stage.ts','standard/sceneTemplates.ts']
    .map(f=>read('../authoring/'+f))))
const str=value=>JSON.stringify(value,null,2)+'\n'
const expect=(ok,why)=>{if(!ok)throw Error(why)}
function baseEntries(name){
    return Object.fromEntries([...declarations(path.join(root,name))].map(([alias,{spec,base}])=>{
        expect(base===root,'Scene source must be relative to the shader library')
        return [alias,spec]
    }))
}
const scene=baseEntries('entries.json'),native=baseEntries('native.json')
for(const key of Object.keys(native))expect(!Object.hasOwn(scene,key),'Duplicate native entry '+key)
const customFlags={surfacePixel:'STUDIO_CUSTOM_SURFACE',develop:'STUDIO_CUSTOM_FINISH'}

function sources(plan,project,probe=false){
    const custom=Boolean(plan)
    const stages=probe?{filter_ports:{file:'probes/FilterPorts.slang',entry:'filter_ports',stage:'fragment'}}:
        custom?{...scene}:{...scene,...native}
    const files=Object.create(null)
    const flags=[]
    if(custom){
        styleSources(plan,project,files,flags)
        for(const name of Object.keys(plan.filters??{})){
            const entry='filter_'+name
            stages[entry]={file:entry+'.slang',entry,stage:'fragment'}
        }
    }
    // Walk the source closure in the same package-relative namespace as
    // styleSources. Unpublished optional #includes remain compiler-checked.
    const visited=new Set()
    function include(key){
        if(visited.has(key))return
        visited.add(key)
        if(!Object.hasOwn(files,key))files[key]=read(key)
        for(const [,ref] of files[key].matchAll(/^\s*#\s*include\s+"([^"]+)"/gm)){
            const relative=path.posix.join(path.posix.dirname(key),ref)
            for(const candidate of new Set([relative,ref])){
                if(path.isAbsolute(candidate)||candidate.startsWith('..'))continue
                if(Object.hasOwn(files,candidate)||fs.existsSync(path.join(root,candidate))){
                    include(candidate)
                    break
                }
            }
        }
    }
    for(const [name,source] of Object.entries(stages)){
        const defines=[...(source.defines??[])]
        if(flags.includes(customFlags[name]))defines.push(customFlags[name])
        stages[name]={...source,defines}
        include(source.file)
    }
    return {stages,files}
}

function verify(folder,stages,metadata){
    const doc=path.join(folder,'templates.json')
    if(metadata){
        const manifest=readDocument(path.join(folder,'manifest.json'),'renderer')
        const templates=digest(fs.readFileSync(doc))
        expect((metadata.templates===undefined||metadata.templates===templates)&&
            JSON.stringify(manifest)===JSON.stringify({...metadata,templates}),'Stale template manifest '+folder)
    }
    const value=readDocument(doc,'renderer')
    expect(Object.keys(value.entries).length===Object.keys(stages).length&&Object.entries(stages).every(([name,s])=>
        value.entries[name]?.entry===s.entry&&value.entries[name]?.stage===s.stage),'Incomplete shader templates '+folder)
    if(!metadata)expect(!fs.existsSync(path.join(folder,'manifest.json')),'Unexpected stage manifest')
    shaderPackage({dest:doc,verify:true}).installTemplates(value)
}
function valid(...args){
    try{verify(...args);return true}catch{return false}
}
function materialize(folder,files){
    for(const [name,content] of Object.entries(files)){
        const file=path.resolve(folder,name)
        expect(file.startsWith(folder+path.sep),'Shader dependency outside package '+name)
        fs.mkdirSync(path.dirname(file),{recursive:true})
        fs.writeFileSync(file,content)
    }
}

export function stageLibrary(work,templates){
    function reflect({stages,files},stage,dest){
        materialize(stage,files)
        const manifest=path.join(stage,'entries.json')
        fs.writeFileSync(manifest,str(stages))
        const set=shaderPackage({manifest,dest,stage,work})
        const doc=templates(set.signatures,layout.types.SurfaceVertex)
        set.installTemplates(doc)
        return doc
    }
    function ports(entries,stage,write){
        // Reflect a separate translation unit through the same validated path.
        // Its source and SPIR-V remain inside the disposable compiler stage.
        const probe=reflect(sources(null,null,true),path.join(stage,'probe'),path.join(stage,'probe-bin','templates.json'))
        const header=scenePorts(entries,probe.entries.filter_ports,new Set(Object.keys(customFlags)))
        const file='../src/bridge/ScenePorts.hpp'
        if(write)fs.writeFileSync(path.resolve(root,file),header)
        else expect(read(file)===header,'Stale ScenePorts.hpp. Run node authoring/build.mjs --scene-ports')
    }
    function compile(target,src,publication,check=false){
        const {stages}=src
        fs.mkdirSync(work,{recursive:true})
        const stage=fs.mkdtempSync(path.join(work,'stage-sources-'))
        const parent=publication?target:path.dirname(target)
        fs.mkdirSync(parent,{recursive:true})
        const tmp=fs.mkdtempSync(path.join(parent,'.compiling-'))
        try{
            const dest=path.join(tmp,'templates.json')
            const doc=reflect(src,stage,dest)
            if(!publication)ports(doc.entries,stage,false)
            const bytes=str(doc)
            const metadata=publication?.(digest(bytes))
            const folder=metadata?path.join(parent,metadata.module):target
            fs.writeFileSync(dest,bytes)
            if(metadata)fs.writeFileSync(path.join(tmp,'manifest.json'),str(metadata))
            verify(tmp,stages,metadata)
            let previous
            if(fs.existsSync(folder)){
                if(metadata){
                    if(check){verify(folder,stages,metadata);return metadata}
                    if(valid(folder,stages,metadata))return metadata
                }else{
                    const entries=fs.readdirSync(folder)
                    expect(entries.every(name=>['.studio','templates.json'].includes(name)||
                        name.endsWith('.spv')&&Object.hasOwn(stages,name.slice(0,-4))),
                        'Existing folder is not a scene template store: '+folder)
                    if(valid(folder,stages)&&fs.readFileSync(path.join(folder,'templates.json'),'utf8')===bytes)return
                }
                const archive=metadata?parent:path.join(parent,'..','.studio','retired')
                fs.mkdirSync(archive,{recursive:true})
                previous=path.join(archive,'.previous-scene-'+randomUUID())
                fs.renameSync(folder,previous)
            }
            try{fs.renameSync(tmp,folder)}
            catch(e){
                if(!valid(folder,stages,metadata)){
                    if(previous&&!fs.existsSync(folder))fs.renameSync(previous,folder)
                    throw e
                }
            }
            console.log('compiled and validated',Object.keys(stages).length,'scene templates',folder)
            return metadata
        }finally{
            fs.rmSync(stage,{force:true,recursive:true})
            fs.rmSync(tmp,{force:true,recursive:true})
        }
    }
    function bake(plan,dest,project,check=false){
        const base=path.join(path.dirname(dest),'.studio','pipelines')
        const filters=Object.keys(plan.filters??{}).length?plan.filters:undefined
        const contract=plan.params.map(({name,width})=>[name,width])
        const format={version:2,rendererABI,gpuLayout:layout.digest}
        const data=module=>({...format,module,contract,filters})
        if(!plan.programs){
            const stages={...scene}
            for(const name of Object.keys(filters??{})){
                const entry='filter_'+name
                stages[entry]={entry,stage:'fragment'}
            }
            verify(path.join(base,plan.module),stages,data(plan.module))
            return plan
        }
        const src=sources(plan,project)
        const compiler=command('slangc',['-version'],root).trim()
        expect(compiler,'Cannot identify Slang compiler')
        // The template bytes bind every reflected entry and SPIR-V digest.
        // Parameter animation stays in the IR, outside this immutable package.
        const publication=templates=>{
            const module=digest(JSON.stringify({...format,contract,filters,templates}))
            return {...data(module),templates}
        }
        const input=digest(JSON.stringify({...format,compiler,rendererCompilerKey,adapter,contract,filters,...src}))
        const receipt=path.join(work,'scene-cache',input+'.json')
        let metadata
        try{
            const memo=JSON.parse(fs.readFileSync(receipt,'utf8'))
            if(memo.input===input&&typeof memo.templates==='string'&&/^[0-9a-f]{64}$/.test(memo.templates))
                metadata=publication(memo.templates)
        }catch{/* Cold or unreadable local cache. Rebuild from checked sources. */}
        if(metadata){
            const folder=path.join(base,metadata.module)
            if(check&&fs.existsSync(folder))verify(folder,src.stages,metadata)
            else if(!valid(folder,src.stages,metadata))metadata=undefined
        }
        if(!metadata){
            metadata=compile(base,src,publication,check)
            atomic(receipt,JSON.stringify({input,templates:metadata.templates}))
        }
        return {version:1,params:plan.params,module:metadata.module,...(filters?{filters}:{})}
    }
    function generatePorts(check){
        fs.mkdirSync(work,{recursive:true})
        const stage=fs.mkdtempSync(path.join(work,'scene-ports-'))
        try{
            const doc=reflect(sources(),stage,path.join(stage,'bin','templates.json'))
            ports(doc.entries,stage,!check)
        }finally{
            fs.rmSync(stage,{force:true,recursive:true})
        }
    }
    return {bake,generatePorts,defaults:folder=>compile(path.resolve(folder),sources(),undefined)}
}

if(process.argv[1]&&path.resolve(process.argv[1])===fileURLToPath(import.meta.url)){
    expect(process.argv.length===4&&process.argv[2]==='--verify-default','Expected --verify-default <package>')
    verify(path.resolve(process.argv[3]),{...scene,...native})
}
