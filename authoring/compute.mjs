// Trusted offline compiler. IR refers to the final module by its content
// digest. The local build cache also keys the complete Slang source closure,
// target flags and compiler version. Scalar samples never rebuild a shader.
import fs from 'node:fs'
import path from 'node:path'
import {randomUUID} from 'node:crypto'
import {fileURLToPath} from 'node:url'
import {reflectKernel,kernelInterface} from './compute-reflection.mjs'
import {command,compilerKey,digest,checkEntry} from './slang-tools.mjs'

const flags=['-stage','compute','-profile','spirv_1_5','-target','spirv',
    '-matrix-layout-column-major','-fvk-use-entrypoint-name']
const target='vulkan1.4'
const generator=compilerKey(import.meta.url,new URL('./compute-reflection.mjs',import.meta.url))
// A packaging choice only. Small defaults and parameters stay readable.
// Files use fixed little-endian words, including padding and float bit patterns.
const separateAt=16*1024
function encoded(words){
    const data=Buffer.allocUnsafe(4*words.length)
    for(let i=0;i<words.length;++i)data.writeUInt32LE(words[i],4*i)
    return data
}
function matches(file,id){
    if(!fs.existsSync(file))return false
    const data=fs.readFileSync(file)
    return data.length>=20&&data.length%4===0&&data.readUInt32LE()===0x07230203&&digest(data)===id
}
function publish(file,data) {
    const pending=file+'.'+randomUUID()+'.tmp'
    try{
        fs.writeFileSync(pending,data,{flag:'wx'})
        fs.renameSync(pending,file)
    }finally{
        fs.rmSync(pending,{force:true})
    }
}
const engine=path.resolve(path.dirname(fileURLToPath(import.meta.url)),'..')
const library=path.join(engine,'authoring','kernels')
const contained=(root,file)=>{
    const rel=path.relative(root,file)
    return rel!=='..'&&!rel.startsWith('..'+path.sep)&&!path.isAbsolute(rel)
}
function resolveSource(key,project,assets){
    const asset=key.startsWith('asset:')?key.slice(6):null
    const internal=key.startsWith('studio:')
    const file=internal?key.slice(7):key
    let root=internal?engine:project
    let candidate
    if(asset!==null){
        if(!assets.has(asset))throw Error('Missing --asset '+asset+'=path')
        candidate=assets.get(asset)
        root=path.dirname(candidate)
    }else{
        if(path.isAbsolute(file)||file.includes(':')||file.split(/[\\/]/).includes('..'))
            throw Error('Expected a relative compute shader under the project root')
        candidate=path.join(root,file)
    }
    const source=fs.realpathSync(candidate)
    if(!source.endsWith('.slang')||!contained(root,source)||!fs.statSync(source).isFile())
        throw Error('Expected a .slang module under '+root)
    return {source,root}
}
function specialization(defines={}){
    return Object.keys(defines).sort().map(key=>{
        const value=defines[key]
        if(!/^[a-zA-Z][a-zA-Z0-9_]{0,95}$/.test(key)||!Number.isInteger(value)||value< -2147483648||value>0xffffffff)
            throw Error('Expected an integer shader define '+key)
        return '-D'+key+'='+value
    })
}
// Follow Slang's actual preprocessing, including nested conditionals. The
// compiler writes escaped Make paths on Windows too. No TS source expansion.
function dependencies(tmp){
    const input=fs.readFileSync(path.join(tmp,'kernel.d'),'utf8').replace(/\\\r?\n/g,' ')
    if(!input.startsWith('kernel.spv:'))throw Error('Missing Slang dependency list')
    const parts=input.slice('kernel.spv:'.length).match(/(?:\\.|[^\s\\])+/g)
    if(!parts?.length)throw Error('Empty Slang dependency list')
    return [...new Set(parts.map(p=>path.resolve(tmp,p.replace(/\\(.)/g,'$1'))))].sort()
}
function fingerprint(files,source,root){
    if(!files.includes(source))throw Error('Missing Slang module in compiler inputs')
    const deps=files.map(file=>{
        const real=fs.realpathSync(file)
        if(!contained(root,real)&&!contained(library,real)&&real!==path.join(engine,'shaders','poseLayout.slangh'))
            throw Error('Slang dependency outside the project or SDK: '+real)
        return [real,digest(fs.readFileSync(real))]
    })
    // A new local helper can shadow the SDK include of the same name even
    // when no file in the old closure has changed.
    const shadow=deps.filter(([file])=>contained(library,file)).map(([file])=>path.relative(library,file))
    const locals=[...new Set(files.map(file=>path.dirname(file)))].filter(dir=>dir!==library)
    const overrides=locals.flatMap(dir=>shadow.map(key=>path.join(dir,key)).filter(p=>fs.existsSync(p)))
    return digest(JSON.stringify({deps,overrides}))
}

export function computeCompiler(work,project=engine,assets=new Map()){
    project??=engine
    const cache=path.join(work,'compute')
    let compiler
    const modules=new Map()
    const blocks=new Map()
    function pack(plan){
        if(!plan)return plan
        const cook=r=>{
            if(!r.words||r.words.length<separateAt)return r
            const {words,...shape}=r
            const bytes=encoded(words)
            const sha256=digest(bytes)
            if(!blocks.has(sha256))blocks.set(sha256,bytes)
            return {...shape,blob:{sha256,wordCount:words.length}}
        }
        return {...plan,buffers:plan.buffers.map(cook),images:plan.images?.map(cook)}
    }
    function build(name,spec) {
        const {entry='main'}=spec
        try{
            const {source,root}=resolveSource(spec.file,project,assets)
            if(!/^[a-zA-Z][a-zA-Z0-9_]{0,95}$/.test(entry))throw Error('Invalid compute entry')
            fs.mkdirSync(cache,{recursive:true})
            compiler??=command('slangc',['-version'],cache).trim()
            if(!compiler)throw Error('Cannot identify slangc')
            const options=[...flags,...specialization(spec.defines),'-I',library]
            const key=digest(JSON.stringify({generator,source,entry,options,compiler,target}))
            const record=path.join(cache,key+'.json')
            if(fs.existsSync(record)){
                try{
                    const {hash,files,stamp,shape,proof}=JSON.parse(fs.readFileSync(record,'utf8'))
                    const cached=path.join(cache,hash+'.spv')
                    if(/^[a-f0-9]{64}$/.test(hash)&&proof===digest(JSON.stringify({hash,shape,key,stamp}))&&
                       stamp===fingerprint(files,source,root)&&matches(cached,hash)){
                        modules.set(hash,cached)
                        return {...shape,module:hash,entry}
                    }
                }catch{
                    // Missing source, corrupt cached metadata or an incomplete
                    // publication. Re-run Slang, never publish a stale kernel.
                }
            }
            const tmp=fs.mkdtempSync(path.join(cache,'.compiling-'))
            try{
                command('slangc',[source,'-entry',entry,...options,'-o','kernel.spv',
                        '-depfile','kernel.d','-reflection-json','layout.json'],tmp)
                command('spirv-val',['--target-env',target,'kernel.spv'],tmp)
                const files=dependencies(tmp)
                const stamp=fingerprint(files,source,root)
                const elements=files.includes(path.join(library,'elementGuard.slangh'))
                const data=fs.readFileSync(path.join(tmp,'kernel.spv'))
                checkEntry(data,entry,'compute')
                const shape=reflectKernel(JSON.parse(fs.readFileSync(path.join(tmp,'layout.json'),'utf8')),entry,elements)
                const hash=digest(data),file=path.join(cache,hash+'.spv')
                if(!matches(file,hash))publish(file,data)
                const proof=digest(JSON.stringify({hash,shape,key,stamp}))
                publish(record,JSON.stringify({hash,files,stamp,shape,proof,compiler,target,options,entry}))
                modules.set(hash,file)
                console.log('compiled compute',name,entry,hash.slice(0,12))
                return {...shape,module:hash,entry}
            }finally{
                fs.rmSync(tmp,{recursive:true,force:true})
            }
        }catch(error){
            throw Error('Compute node '+name+', entry '+entry+' ('+spec.file+')\n'+error.message,{cause:error})
        }
    }
    function compile(name,spec,temporal=false){
        const shape=build(name,spec)
        return {...shape,...kernelInterface(shape,temporal)}
    }
    function code(hash){
        const path=modules.get(hash)
        if(!path||!matches(path,hash))throw Error('Missing compiled shader '+hash)
        return fs.readFileSync(path)
    }
    function install(plan,dest,verify,validate,transform){
        const folder=path.join(path.dirname(dest),'.studio','compute')
        const steps=(plan?.steps??[]).filter(s=>s.op==='kernel')
        if(transform)steps.push(transform)
        for(const step of steps){
            const hash=step.module
            if(!/^[a-f0-9]{64}$/.test(hash))throw Error('Invalid compute digest '+step.name)
            const file=path.join(folder,hash+'.spv')
            if(matches(file,hash))continue
            if(verify||!modules.has(hash)||!matches(modules.get(hash),hash))
                throw Error('Missing or damaged compute module '+step.name+' '+hash)
            fs.mkdirSync(folder,{recursive:true})
            publish(file,fs.readFileSync(modules.get(hash)))
        }
        if(!plan)return
        const direct=new Set(plan.draws?.filter(d=>!d.indirect&&d.indices).map(d=>d.indices.resource))
        const restored=new Map()
        const checked=new Map()
        for(const r of [...plan.buffers,...(plan.images??[])]){
            if(!r.blob)continue
            const {sha256:key,wordCount}=r.blob
            if(r.words||!/^[0-9a-f]{64}$/.test(key))throw Error('Invalid word file '+r.name)
            let data=checked.get(key)
            if(!data){
                const file=path.join(folder,key+'.bin')
                if(fs.existsSync(file)&&fs.statSync(file).size===4*wordCount){
                    const stored=fs.readFileSync(file)
                    if(digest(stored)===key)data=stored
                }
                if(!data){
                    if(verify||!blocks.has(key))throw Error('Missing or damaged word file '+r.name+' '+key)
                    fs.mkdirSync(folder,{recursive:true})
                    data=blocks.get(key)
                    publish(file,data)
                }
                checked.set(key,data)
            }
            if(data.length!==wordCount*4)throw Error('Conflicting word file sizes for '+r.name)
            if(direct.has(r.name)){
                // Direct indexed draws have an extra value-range check on both
                // sides of the package boundary. Other contents remain opaque.
                const {blob,...shape}=r
                restored.set(r.name,{...shape,words:Array.from({length:wordCount},(_,i)=>data.readUInt32LE(4*i))})
            }
        }
        if(restored.size)validate({...plan,buffers:plan.buffers.map(b=>restored.get(b.name)??b)})
    }
    return {compile,install,pack,code}
}
