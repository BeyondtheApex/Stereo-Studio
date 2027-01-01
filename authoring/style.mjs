// Reflect ordinary Slang functions used by the optional studio rendering library.
// The entry list names functions. Argument names, types and ordered graph inputs
// come from the compiler. Program source is never evaluated as TypeScript.
import fs from 'node:fs'
import path from 'node:path'
import os from 'node:os'
import {fileURLToPath} from 'node:url'
import {isDeepStrictEqual} from 'node:util'
import {command} from './slang-tools.mjs'

const engine=fileURLToPath(new URL('../',import.meta.url))
const shaders=path.join(engine,'shaders')
const slash=p=>p.replaceAll('\\','/')
const read=file=>fs.readFileSync(file,'utf8').replaceAll('\r\n','\n')
const kinds=new Map([['LinearImage','linear'],['MaskImage','mask'],['FieldImage','field']])
const outputs=new Map([['float3','linear'],['float','mask'],['float4','field']])
const stages=new Map([['SurfacePoint','surface'],['FinishPoint','finish'],['RasterPoint','filter']])
const resources={
    ObjectTags:['surface coverage','tags'],
    Subjects:['surface coverage','styleSubjects()'],
    SurfaceCoverage:['surface',null],
    StyleLighting:['surface coverage','styleLighting()'],
    DepthImage:['finish filter','styleDepth(point.eye)'],
    SurfaceDepth:['filter','styleScene(point.eye)'],
    LensView:['filter','styleLens(point.eye)']
}
function check(ok,msg){if(!ok)throw Error(msg)}
function identifier(s){
    check(typeof s==='string'&&/^[A-Za-z_]\w*$/.test(s)&&s!=='__proto__','Invalid Slang identifier '+s)
    return s
}
function relative(root,file){
    const name=slash(path.relative(root,file))
    check(!path.isAbsolute(name)&&!name.split('/').some(p=>!p||p==='..'||p==='.')&&!/["\r\n:]/.test(name),
        'Shader outside project '+file)
    return name
}
function location(source,project){
    const local=source.startsWith('studio:')
    const root=local||!project?engine:project
    const ref=local?source.slice(7):source
    check(ref.endsWith('.slang')&&relative(root,path.resolve(root,ref))===ref,'Invalid shader path '+source)
    const file=fs.realpathSync(path.join(root,ref))
    const prefix=local?'library/':'project/'
    return {root,prefix,file,staged:prefix+relative(root,file)}
}
function scalar(type){
    if(type.kind==='scalar')return ({uint32:'uint',float32:'float',bool:'bool'})[type.scalarType]
    if(type.kind==='vector'&&type.elementType.scalarType==='float32'&&[2,3,4].includes(type.elementCount))
        return 'float'+type.elementCount
}
function uniform(type){
    if(type.kind==='array'&&type.elementCount>0&&type.elementCount<=64){
        const element=scalar(type.elementType)
        if(element)return element+'['+type.elementCount+']'
    }
    return scalar(type)
}
function signature(source,fn){
    const key=source+' / '+fn.name
    const [p,...rest]=fn.parameters??[]
    let stage=stages.get(p?.type?.name)
    check(stage&&p.binding?.kind==='varyingInput',key+' requires SurfacePoint, FinishPoint or RasterPoint')
    const output=outputs.get(scalar(fn.result?.type??{}))
    if(stage==='surface'&&output==='mask')stage='coverage'
    check(output&&(stage==='filter'||stage==='coverage'||output==='linear'),key+' invalid return type')
    const inputs=[],params={},reads=[],ordered=[]
    for(const arg of rest){
        const name=identifier(arg.name),type=arg.type
        const kind=type.kind==='struct'?type.name:null
        const hint=key+' / '+name
        check(arg.binding?.kind==='uniform'||arg.bindings?.some(b=>b.kind==='uniform'),hint+' must be uniform')
        if(kinds.has(kind)){
            check(stage==='filter'&&inputs.length<3,hint+' invalid input image')
            ordered.push({type:kind,index:inputs.length})
            inputs.push(kinds.get(kind))
        }else if(Object.hasOwn(resources,kind)){
            check(resources[kind][0].split(' ').includes(stage),hint+' cannot bind '+kind+' to '+stage)
            reads.push(kind)
            ordered.push({resource:kind})
        }else{
            const value=/^Slot[1-4]$/.test(kind)?kind:uniform(type)
            check(value,hint+' unsupported parameter type')
            params[name]=value
            ordered.push({name,type:value})
        }
    }
    check(stage!=='filter'||inputs.length,key+' missing graph image')
    return {ref:{source,entry:fn.name,stage,inputs,output,reads,params},ordered}
}

// Reflect from the original module so compiler diagnostics reference the exact
// source and line. Stage only the include closure reported by the compiler.
export function reflectStyle(source,names,project,files={}){
    const {root,prefix,file,staged}=location(source,project)
    const tmp=fs.mkdtempSync(path.join(os.tmpdir(),'style-'))
    try{
        const args=names.flatMap(name=>['-entry',identifier(name),'-stage','fragment'])
        check(names.length&&new Set(names).size===names.length,'Expected unique style entries')
        const trace=command('slangc',[file,'-I',shaders,'-profile','spirv_1_5','-target','spirv',
            '-matrix-layout-column-major',...args,'-reflection-json','layout.json','-no-codegen','-output-includes'],tmp,true)
        for(const match of trace.matchAll(/^note: include\s+'(.+)'\s*$/gm)){
            const dep=fs.realpathSync(match[1])
            if(dep===path.join(shaders,'style','Inputs.slangh')||dep===path.join(shaders,'style','Math.slangh'))continue
            const key=prefix+relative(root,dep)
            check(/\.slangh?$/.test(key),'Unsupported shader dependency '+key)
            files[key]=read(dep)
        }
        check(Object.hasOwn(files,staged),'Missing source dependency for '+source)
        const layout=JSON.parse(read(path.join(tmp,'layout.json')))
        check(layout.parameters.length===0,source+' has global bindings. Declare resources on style functions')
        check(layout.entryPoints.length===names.length,'Missing entry in '+source)
        return layout.entryPoints.map(fn=>({...signature(source,fn),staged}))
    }finally{
        fs.rmSync(tmp,{recursive:true,force:true})
    }
}

function literal(type,value,where){
    if(type==='bool'){
        check(typeof value==='boolean',where+' requires bool')
        return String(value)
    }
    if(type==='uint'){
        check(Number.isInteger(value)&&value>=0&&value<=0xffffffff,where+' requires uint')
        return value+'u'
    }
    if(type==='float'){
        check(typeof value==='number'&&Number.isFinite(Math.fround(value)),where+' requires finite float')
        return String(value)
    }
    check(Array.isArray(value)&&value.length===Number(type.at(-1)),where+' requires '+type)
    return type+'('+value.map(x=>literal('float',x,where)).join(',')+')'
}

function argument(type,value,where,params,lines){
    if(value&&typeof value==='object'&&!Array.isArray(value)){
        const index=params.findIndex(p=>p.name===value.slot)
        const width=params[index]?.width
        check(index>=0&&width===value.width,where+' incompatible parameter slot')
        if(type==='Slot'+width)return type+'('+index+'u)'
        check(type===(width===1?'float':'float'+width),where+' incompatible parameter slot')
        return 'styleValue('+index+').'+'xyzw'.slice(0,width)
    }
    check(!type.startsWith('Slot'),where+' requires an animation slot')
    const array=/^(\w+)\[(\d+)\]$/.exec(type)
    if(!array)return literal(type,value,where)
    const size=Number(array[2])
    check(Array.isArray(value)&&value.length===size,where+' requires '+size+' values')
    const name='values'+lines.length
    const body=value.map(v=>literal(array[1],v,where)).join(',')
    lines.push('    const '+array[1]+' '+name+'['+size+']={'+body+'};')
    return name
}

// This adapter only routes reflected arguments. The source functions own all
// arithmetic, control flow, sampling and static algorithm variants.
export function styleSources(plan,project,files,flags){
    const {surface=[],finish,filters={}}=plan.programs
    const modules=new Map()
    const layers=surface.flatMap(fn=>fn.coverage?[fn.coverage,fn]:[fn])
    for(const {program} of [...layers,...(finish?[finish]:[]),...Object.values(filters)]){
        if(!modules.has(program.source))modules.set(program.source,new Set())
        modules.get(program.source).add(program.entry)
    }
    const entries=new Map()
    for(const [source,names] of modules)
        for(const fn of reflectStyle(source,[...names],project,files))
            entries.set(source+'/'+fn.ref.entry,fn)
    function adapter(calls,stage,name){
        const includes=new Set(),lines=[]
        function invoke({program,values,coverage},role){
            const key=program.source+'/'+program.entry
            const fn=entries.get(key)
            check(fn&&program.stage===role&&isDeepStrictEqual(program,fn.ref),key+' stale signature. Regenerate style bindings')
            check(values&&Object.keys(values).length===Object.keys(program.params).length,key+' unexpected parameter list')
            includes.add('#include "'+fn.staged+'"')
            check(program.reads.includes('SurfaceCoverage')===Boolean(coverage),key+' incompatible coverage binding')
            const args=['point']
            for(const arg of fn.ordered){
                if(arg.resource==='SurfaceCoverage')args.push('SurfaceCoverage('+invoke(coverage,'coverage')+')')
                else if(arg.resource)args.push(resources[arg.resource][1])
                else if(arg.index!==undefined){
                    args.push('STUDIO_INPUT_'+'ABC'[arg.index]+'('+arg.type+',point.eye)')
                }else args.push(argument(arg.type,values[arg.name],key+' / '+arg.name,plan.params,lines))
            }
            return identifier(program.entry)+'('+args.join(',')+')'
        }
        if(stage==='filter'){
            const value=invoke(calls[0],stage)
            files[name+'.slang']=['#include "pass.slang"',...includes,...lines.map(s=>'static '+s.trim()),
                'STUDIO_RASTER('+name+','+value+')',''].join('\n')
            return
        }
        for(const call of calls)lines.push('    point.color='+invoke(call,stage)+';')
        files['style/'+name+'Programs.slangh']=[...includes,''].join('\n')
        files['style/'+name+'Bindings.slangh']=[...lines,''].join('\n')
    }
    if(surface.length){
        flags.push('STUDIO_CUSTOM_SURFACE')
        adapter(surface,'surface','surface')
    }
    if(finish){
        flags.push('STUDIO_CUSTOM_FINISH')
        adapter([finish],'finish','finish')
    }
    for(const [name,call] of Object.entries(filters))
        adapter([call],'filter','filter_'+identifier(name))
}

export function bindings(manifest,project){
    const lines=['// Generated from Slang entry reflection by authoring/style.mjs.','']
    const seen=new Set()
    for(const [file,names] of Object.entries(manifest)){
        for(const {ref} of reflectStyle(file,names,project)){
            check(!seen.has(ref.entry),'Duplicate export '+ref.entry)
            lines.push('export const '+identifier(ref.entry)+' = '+JSON.stringify(ref)+' as const')
            seen.add(ref.entry)
        }
    }
    return lines.join('\n')+'\n'
}
if(process.argv[1]&&path.resolve(process.argv[1])===fileURLToPath(import.meta.url))try{
    const args=process.argv.slice(2),checkOnly=args.includes('--check')
    const manifests=args.filter(s=>s!=='--check')
    check(manifests.length,'Expected a .json manifest of source files and entry lists')
    for(const file of manifests){
        check(file.endsWith('.json'),'Expected a .json manifest')
        const out=file.slice(0,-5)+'.ts'
        const result=bindings(JSON.parse(read(file)),path.dirname(path.resolve(file)))
        if(checkOnly)check(read(out)===result,'Stale style bindings '+out)
        else fs.writeFileSync(out,result)
        console.log(checkOnly?'verified':'generated',out)
    }
}catch(error){
    console.error(error.message)
    process.exitCode=1
}
