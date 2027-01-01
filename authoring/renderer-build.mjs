// Compile declared entry points from real source files. The TypeScript program
// imports values describing the reflected interface, never shader source.
import fs from 'node:fs'
import path from 'node:path'
import {randomUUID} from 'node:crypto'
import {command,compilerKey,digest,interfaceOf,models} from './slang-tools.mjs'
import {templateInterface} from './template-interface.mjs'
import {checkMesh,meshInspection} from './mesh-interface.mjs'
import {checkTrace,hitShaders,rayInspection} from './trace-interface.mjs'

const flags=['-target','spirv','-profile','spirv_1_5','-matrix-layout-column-major','-fvk-use-entrypoint-name']
const target=['--target-env','vulkan1.4']
const read=p=>JSON.parse(fs.readFileSync(p,'utf8'))
function expect(ok,reason){if(!ok)throw Error(reason)}
const rendererSchema=new URL('../contracts/generated/renderer.schema.json',import.meta.url)
export const rendererCompilerKey=compilerKey(import.meta.url,new URL('./template-interface.mjs',import.meta.url),rendererSchema,
    ...['record-layout','mesh-interface','trace-interface'].map(file=>new URL('./'+file+'.mjs',import.meta.url)))
const slangStage=stage=>stage==='task'?'amplification':stage
function reflect({entryPoints,parameters=[]},entry,stage,code){
    const ep=entryPoints[0]
    expect(entryPoints.length===1&&ep.name===entry&&(!ep.stage||ep.stage===slangStage(stage)),'Wrong shader stage for '+entry)
    const reflected=templateInterface(code)
    const active=interfaceOf(code,entry,stage,reflected.visit),images=reflected.images()
    function image(index,label){
        expect(images.has(index),'Unsupported image format at '+entry+'.'+label)
        return images.get(index)
    }
    const ports=Object.create(null),constants=Object.create(null),seen=new Set()
    let size=0
    for(const {name,type,binding} of parameters){
        const slot=ep.bindings?.find(b=>b.name===name)
        if(!slot||slot.binding.used===0)continue
        if(binding.kind==='pushConstantBuffer'){
            if(!active.push)continue
            expect(!size&&type.elementType.kind==='struct',entry+' needs one push constant structure')
            size=type.elementVarLayout.binding.size
            expect(size>0&&size<=128&&size%4===0,'Invalid push constant size at '+entry)
            for(const f of type.elementType.fields){
                const lanes=f.type.kind==='vector'?f.type.elementCount:1
                const scalar=f.type.kind==='vector'?f.type.elementType.scalarType:f.type.scalarType
                const {offset,size:bytes}=f.binding
                expect(['uint32','int32','float32'].includes(scalar)&&lanes<=4&&bytes===lanes*4&&
                    offset%4===0&&offset+bytes<=size,'Unsupported constant '+entry+'.'+f.name)
                constants[f.name]={offset:offset/4,lanes,scalar}
            }
            continue
        }
        const index=binding.index
        if(binding.kind==='descriptorTableSlot'&&!active.slots.has(index))continue
        expect(binding.kind==='descriptorTableSlot'&&!(binding.space??0)&&Number.isInteger(index)&&!seen.has(index),
            'Expected distinct descriptor bindings in set zero for '+entry+'.'+name)
        seen.add(index)
        if(type.kind==='array'){
            const item=type.elementType,count=type.elementCount
            expect(item?.kind==='resource'&&['texture2D','texture3D','textureCube'].includes(item.baseShape)&&item.access!=='readWrite'&&
                Number.isInteger(count)&&count>=0&&count<=4096,
                'Expected a fixed array of sampled images at '+entry+'.'+name)
            expect(image(index,name).count===count,'Shader table count mismatch at '+entry+'.'+name)
            const {count:extent,...shape}=image(index,name)
            ports[name]={kind:'image',access:'sample',binding:index,count:extent,image:shape}
            continue
        }
        const rw=type.access==='readWrite'
        let kind,access
        if(type.kind==='samplerState'){kind='sampler';access='sampler'}
        else if(type.kind==='constantBuffer'){kind='buffer';access='uniform'}
        else if(type.kind==='resource'&&type.baseShape==='accelerationStructure'){
            kind='acceleration';access='query'
        }
        else if(type.kind==='resource'&&['texture2D','texture3D','textureCube'].includes(type.baseShape)){
            kind='image';access=rw?'write':'sample'
        }else if(type.kind==='resource'&&['structuredBuffer','byteAddressBuffer'].includes(type.baseShape)){
            kind='buffer';access=rw?'write':'read'
        }else throw Error('Unsupported shader port '+entry+'.'+name)
        ports[name]={kind,access,binding:index,...(kind==='image'?{image:image(index,name)}:{})}
    }
    expect(seen.size===active.slots.size&&Boolean(size)===active.push,'Incomplete reflected interface for '+entry)
    return {stage,entry,ports,constants,words:size/4,...(ep.threadGroupSize?{threads:ep.threadGroupSize}:{}),
        ...(active.inputs.length?{inputs:active.inputs}:{})}
}
function compile(spec,base,temp,compiler,cache){
    const {file,stage,entry}=spec
    expect(typeof file==='string'&&file.endsWith('.slang')&&/^[a-zA-Z_]\w*$/.test(entry)&&
        Object.hasOwn(models,stage),'Expected a Slang file, explicit entry and stage')
    const full=fs.realpathSync(path.resolve(base,file))
    const local=path.relative(temp,full)
    const src=local.startsWith('..')||path.isAbsolute(local)?full:local
    const args=[src,'-entry',entry,'-stage',slangStage(stage),...flags]
    if(full!==src)args.push('-I','.')
    if(spec.defines!==undefined){
        expect(Array.isArray(spec.defines)&&spec.defines.every(s=>typeof s==='string'&&/^[A-Za-z_]\w*$/.test(s))&&
            new Set(spec.defines).size===spec.defines.length,'Expected unique preprocessor feature names')
        for(const name of spec.defines)args.push('-D'+name+'=1')
    }
    // NonUniformResourceIndex is an SM 5.1 operation. Declare it in the
    // source profile while retaining the common SPIR-V target.
    if(spec.indexed===true)args.push('-capability','sm_5_1')
    if(models[stage]>=5313&&models[stage]<=5318)args.push('-capability','spvRayTracingKHR')
    if(spec.queries===true)args.push('-capability','spvRayQueryKHR')
    // Preprocessing observes the compiler's own include search order. Slang
    // imports can have an independent dependency tree. Consult the compiler's
    // depfile as well and invalidate the cache if any module has changed.
    const key=digest(JSON.stringify({compiler,generator:rendererCompilerKey,args,target,source:command('slangc',[...args,'-E'],temp)}))
    const record=path.join(cache,key+'.json'),blob=path.join(cache,key+'.spv')
    try{
        const {deps,signature,hash}=read(record)
        const code=fs.readFileSync(blob)
        if(hash===digest(code)&&deps.length&&deps.every(([file,id])=>digest(fs.readFileSync(path.resolve(temp,file)))===id))
            return {signature,code,hash}
    }catch{/* Cold or damaged cache. Never replace the live package on a failure. */}
    command('slangc',[...args,'-reflection-json','entry.json','-o','entry.spv','-depfile','entry.d'],temp)
    command('spirv-val',[...target,'entry.spv'],temp)
    const code=fs.readFileSync(path.join(temp,'entry.spv')),hash=digest(code)
    const signature=reflect(read(path.join(temp,'entry.json')),entry,stage,code)
    const deps=fs.readFileSync(path.join(temp,'entry.d'),'utf8').replace(/\\\r?\n/g,' ').trim()
        .replace(/^entry\.spv:\s*/,'').match(/(?:\\.|[^\s\\])+/g)?.map(token=>{
            const file=path.resolve(temp,token.replace(/\\(.)/g,'$1'))
            return [full===src?file:path.relative(temp,file),digest(fs.readFileSync(file))]
        })
    expect(deps?.length,'Missing dependencies for '+entry)
    atomic(blob,code)
    atomic(record,JSON.stringify({signature,hash,deps}))
    return {signature,hash,code}
}
export function atomic(file,bytes){
    fs.mkdirSync(path.dirname(file),{recursive:true})
    const part=file+'.'+randomUUID()+'.tmp'
    try{
        fs.writeFileSync(part,bytes,{flag:'wx'})
        fs.renameSync(part,file)
    }finally{fs.rmSync(part,{force:true})}
}
export function declarations(root){
    const entries=new Map(),chain=[]
    function visit(file){
        let child
        try{child=fs.realpathSync.native(file)}
        catch(e){throw Error('Shader manifest '+[...chain,file].join(' -> ')+': '+e.message)}
        const where=[...chain,child].join(' -> ')
        expect(!chain.includes(child),'Cyclic shader manifest '+where)
        chain.push(child)
        let source,doc
        try{
            source=fs.readFileSync(child,'utf8')
            doc=JSON.parse(source)
        }catch(e){throw Error('Shader manifest '+where+': '+e.message)}
        expect(doc&&typeof doc==='object'&&!Array.isArray(doc),'Expected shader manifest object in '+where)
        // JSON.parse keeps only the last definition. Count the top-level
        // names in the validated source, including escaped spellings.
        const names=new Set()
        let depth=0
        for(const [token] of source.matchAll(/[{}[\]]|"(?:[^"\\]|\\.)*"\s*:?/g)){
            if(token==='{'||token==='[')depth++
            else if(token==='}'||token===']')depth--
            else if(depth===1&&token.endsWith(':')){
                const name=JSON.parse(token.slice(0,-1))
                expect(!names.has(name),'Duplicate shader alias '+name+' in '+where)
                names.add(name)
            }
        }
        const includes=Object.hasOwn(doc,'$include')?doc.$include:[]
        expect(Array.isArray(includes)&&includes.every(p=>typeof p==='string'&&p.length&&!path.isAbsolute(p)),
            'Expected $include array of relative paths in '+where)
        const base=path.dirname(child)
        for(const item of includes)visit(path.resolve(base,item))
        for(const [alias,spec] of Object.entries(doc)){
            if(alias==='$include')continue
            expect(/^[A-Za-z_]\w*$/.test(alias),'Invalid shader alias '+alias+' in '+where)
            const prior=entries.get(alias)
            if(prior)throw Error('Duplicate shader alias '+alias+' in '+where+' and '+prior.where)
            entries.set(alias,{spec,base,where})
        }
        chain.pop()
    }
    visit(root)
    return entries
}
export function shaderPackage({manifest,dest,stage,check,verify,publish,emit,work}){
    const modules=new Map(),lines=['// Generated from the reflected Slang entry points.']
    const signatures=Object.create(null)
    if(!verify&&manifest){
        const compiler=command('slangc',['-version'],stage).trim()
        for(const [alias,{spec,base,where}] of declarations(manifest)){
            let compiled
            try{compiled=compile(spec,base,stage,compiler,path.join(work,'renderer'))}
            catch(e){throw Error('Shader '+alias+' in '+where+': '+e.message)}
            const {signature,hash,code}=compiled
            // A read/write descriptor can either completely define a new
            // version or patch the old one. This is a graph contract, not
            // shader code. Reapply it on every cache hit.
            if(Object.hasOwn(spec,'updates')){
                const ports=spec.updates
                expect(Array.isArray(ports)&&ports.every(name=>typeof name==='string'&&name.length),
                    'Expected updates array for '+alias+' in '+where)
                expect(new Set(ports).size===ports.length,'Duplicate update port for '+alias+' in '+where)
                for(const name of ports){
                    const port=signature.ports[name]
                    expect(Object.hasOwn(signature.ports,name)&&port.access==='write',
                        'Expected retained writable port '+alias+'.'+name+' in '+where)
                    port.access='update'
                }
            }
            modules.set(hash,code)
            signatures[alias]={...signature,module:hash}
            lines.push('export const '+alias+'='+JSON.stringify(signatures[alias])+' as const')
        }
    }
    const source=lines.join('\n')+'\n'
    if(!verify)fs.writeFileSync(path.join(stage,'shaders.ts'),source)
    if(emit){
        expect(emit.endsWith('.ts')&&emit!==dest,'Expected a .ts binding destination')
        if(check)expect(fs.readFileSync(emit,'utf8').replaceAll('\r\n','\n')===source,'Stale shader bindings')
        else publish(emit,source)
    }
    function installEntries(entries,templates=false){
        const dir=path.join(path.dirname(dest),'.studio','renderer')
        const validated=new Map()
        for(const {module,entry,stage} of entries){
            expect(/^[a-f0-9]{64}$/.test(module),'Invalid module id at '+entry)
            const file=path.join(dir,module+'.spv')
            if(!verify)expect(modules.has(module),'Undeclared shader '+entry)
            const prior=validated.get(module)
            if(prior){
                expect(prior.entry===entry&&prior.stage===stage,'SPIR-V stage or entry mismatch '+entry)
                continue
            }
            let code=fs.existsSync(file)&&fs.readFileSync(file)
            if(!code||digest(code)!==module){
                expect(!verify&&!check,'Missing or damaged shader '+entry)
                code=modules.get(module)
                atomic(file,code)
            }
            const inspect=templateInterface(code)
            const ray=rayInspection(stage,entry),mesh=meshInspection(stage,entry)
            const extra=ray??mesh
            const visit=extra?(...op)=>{inspect.visit(...op);extra.visit(...op)}:inspect.visit
            validated.set(module,{entry,stage,...interfaceOf(code,entry,stage,visit),
                validate:templates?inspect.validate:undefined,images:inspect.images(),sampling:inspect.sampling,ray:ray?.interface,mesh:mesh?.interface})
        }
        return validated
    }
    function installTemplates(program){
        const {entries,streams,version}=program
        const schema=read(rendererSchema).$defs
        const fields=(type,data)=>Object.keys(data).every(k=>Object.hasOwn(type.properties,k))
        const validSampler=a=>{
            const s=a.sampling
            if(s===undefined)return a.sampler===undefined||a.access==='sampler'&&schema.RenderSampler.enum.includes(a.sampler)
            return a.access==='sampler'&&a.sampler===undefined&&s&&typeof s==='object'&&!Array.isArray(s)&&
                fields(schema.RenderSampling,s)&&Object.entries(s).every(([key,value])=>{
                    const f=schema.RenderSampling.properties[key]
                    return f.$ref?schema[f.$ref.split('/').at(-1)].enum.includes(value):
                        typeof value==='number'&&Number.isFinite(Math.fround(value))&&value>=(f.minimum??-Infinity)
                })&&(s.maxLod??1000)>=(s.minLod??0)
        }
        expect(version===1&&Object.keys(program).length===3&&entries&&streams&&
            typeof entries==='object'&&typeof streams==='object'&&!Array.isArray(entries)&&
            !Array.isArray(streams)&&Object.keys(entries).length,'Invalid shader templates')
        if(!verify)expect(Object.keys(entries).length===Object.keys(signatures).length,'Template entry count')
        for(const [alias,s] of Object.entries(entries)){
            const {args,constants,entry}=schema.RenderShader.properties
            expect(/^[A-Za-z_]\w{0,127}$/.test(alias)&&fields(schema.RenderShader,s)&&
                typeof s.entry==='string'&&s.entry.length<=entry.maxLength&&typeof s.module==='string'&&
                schema.RenderStage.enum.includes(s.stage)&&Object.hasOwn(models,s.stage)&&
                Array.isArray(s.constants)&&s.constants.length<=constants.maxItems&&s.constants.every(v=>v===0)&&
                Array.isArray(s.args)&&s.args.length<=args.maxItems,
                'Invalid template '+alias)
            const ports=new Set(),names=new Set()
            for(const a of s.args){
                expect(fields(schema.RenderArgument,a)&&typeof a.name==='string'&&a.name.length>0&&
                    a.name.length<=schema.RenderArgument.properties.name.maxLength&&
                    !ports.has(a.binding)&&!names.has(a.name)&&a.view===undefined&&a.views===undefined&&a.table===undefined&&
                    a.acceleration===undefined&&a.access!=='query'&&
                    validSampler(a),
                    'Invalid template binding '+alias+'.'+a.name)
                ports.add(a.binding)
                names.add(a.name)
            }
            if(verify)continue
            const original=signatures[alias]
            expect(original&&original.module===s.module&&original.stage===s.stage&&original.entry===s.entry&&
                original.words===s.constants.length&&Object.keys(original.ports).length===s.args.length,
                'Template signature mismatch '+alias)
            for(const a of s.args){
                const port=original.ports[a.name]
                expect(port&&port.binding===a.binding&&port.access===a.access,'Template port mismatch '+alias+'.'+a.name)
            }
        }
        for(const [alias,layout] of Object.entries(streams)){
            const {stride,attributes}=schema.RenderStream.properties
            expect(entries[alias]?.stage==='vertex'&&Object.keys(layout).length===2&&Number.isInteger(layout.stride)&&
                layout.stride>0&&layout.stride<=stride.maximum&&layout.stride%4===0&&
                Array.isArray(layout.attributes)&&layout.attributes.length&&layout.attributes.length<=attributes.maxItems&&
                layout.attributes.every(a=>fields(schema.RenderAttribute,a)&&Number.isInteger(a.offset)&&
                    a.offset>=0&&a.offset%4===0&&Number.isInteger(a.lanes)&&a.lanes>0&&a.lanes<=4&&
                    a.offset+a.lanes*4<=layout.stride&&schema.RenderComponent.enum.includes(a.scalar)),
                'Invalid vertex layout '+alias)
        }
        const shaders=Object.values(entries)
        const expected=new Set(shaders.map(s=>s.module+'.spv'))
        // Only template packages own their directory. Ordinary projects may
        // share .studio with compute, assets and other independent stores.
        const folder=path.dirname(dest),data=path.join(folder,'.studio'),store=path.join(data,'renderer')
        if(fs.existsSync(folder))for(const file of fs.readdirSync(folder,{withFileTypes:true}))
            expect(file.name==='.studio'?file.isDirectory():
                file.isFile()&&['templates.json','manifest.json'].includes(file.name),
                'Unexpected file in scene package '+file.name)
        if(fs.existsSync(data))for(const file of fs.readdirSync(data,{withFileTypes:true}))
            expect(file.isDirectory()&&file.name==='renderer','Unexpected scene package data '+file.name)
        if(fs.existsSync(store))for(const file of fs.readdirSync(store,{withFileTypes:true}))
            expect(file.isFile()&&expected.has(file.name),'Unexpected template shader '+file.name)
        const active=installEntries(shaders,true)
        for(const [alias,s] of Object.entries(entries)){
            const {slots,push,inputs,validate}=active.get(s.module)
            expect(slots.size===s.args.length&&s.args.every(a=>slots.has(a.binding))&&push===Boolean(s.constants.length),
                'Template SPIR-V interface mismatch '+alias)
            const attributes=streams[alias]?.attributes??[]
            expect(inputs.length===attributes.length&&inputs.every(location=>attributes.some(a=>a.location===location)),
                'Template vertex layout mismatch '+alias)
            validate(s,attributes)
            active.get(s.module).sampling(s)
        }
    }
    return {signatures,installTemplates,install(program){
        const entries=program.steps.flatMap(s=>s.op==='graphics'?(s.mesh?
            [...(s.mesh.task?[s.mesh.task]:[]),s.mesh.shader,s.fragment]:[s.vertex,s.fragment]):s.op==='compute'?[s.kernel]:
            s.op==='trace'?[s.generation,...s.misses,...s.hits.flatMap(hitShaders),...s.callables]:[])
        const reflected=installEntries(entries)
        for(const step of program.steps){
            if(step.op==='trace')checkTrace(step,program.steps,reflected)
            if(step.op==='graphics'&&step.mesh)checkMesh(step,reflected)
        }
        for(const shader of entries)reflected.get(shader.module).sampling(shader,program.resources)
        // Raw IR verification has neither generated TS objects nor the source
        // files. Check the packed format against every retained shader slot.
        for(const shader of entries)for(const arg of shader.args){
            const image=reflected.get(shader.module).images.get(arg.binding)
            const label=shader.entry+'.'+arg.name
            const views=arg.views??(arg.view?[arg.view]:[])
            expect(!image||views.length,'Missing image at '+label)
            expect(image?.count===undefined?!arg.views&&!arg.table:
                image.count===0?arg.table&&arg.views:!arg.table&&arg.views?.length===image.count,
                'Shader table layout mismatch at '+label)
            for(const v of views){
                const r=program.resources[v.index]
                expect(Boolean(image)===(r.format!=='buffer'),'Image binding mismatch at '+label)
                if(!image)continue
                expect((arg.access==='sample'?!image.format:
                    (arg.access==='write'||arg.access==='update')&&image.format===r.format)&&
                    (image.scalar==='uint32')===(r.format==='r32-uint')&&image.ms===(r.samples>1)&&
                    (image.dimension==='3d'?r.depth!==undefined&&v.count===1:
                     image.dimension==='cube'?r.cube&&v.first%6===0&&(image.array?v.count%6===0:v.count===6):
                     r.depth===undefined&&(image.array||v.count===1)),'Image format or view mismatch at '+label)
            }
        }
    }}
}
