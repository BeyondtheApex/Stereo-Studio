// Author-side admission reads only explicitly selected metadata. Native code,
// its imported libraries and external runtime directories may all be absent.
import fs from 'node:fs'
import path from 'node:path'
import {readDocument} from './domain.mjs'

function require(ok,reason){if(!ok)throw Error(reason)}
function exact(value,fields,label){
    require(value&&typeof value==='object'&&!Array.isArray(value)&&
        Object.keys(value).length===fields.length&&fields.every(key=>Object.hasOwn(value,key)),
        'Invalid '+label+' fields')
}
const token=(s,n=64)=>typeof s==='string'&&s.length>0&&s.length<=n&&!/[^a-zA-Z0-9_.-]/.test(s)
const version=v=>Number.isInteger(v)&&v>=1&&v<=0xffffffff
const portable=part=>part.length>0&&Buffer.byteLength(part)<=255&&!/[\\<>:"|?*\x00-\x1f]/.test(part)&&
    !/[ .]$/.test(part)&&!/^(?:CON|CONIN\$|CONOUT\$|AUX|NUL|PRN|(?:COM|LPT)[0-9¹²³])$/i.test(part.split('.')[0].trimEnd())

function document(root,manifest){
    require(typeof manifest==='string'&&Buffer.byteLength(manifest)<=1024&&manifest.endsWith('.json')&&
        manifest.split('/').every(portable),'Expected a portable relative manifest path')
    const base=fs.realpathSync.native(root),file=fs.realpathSync.native(path.join(base,manifest))
    const rel=path.relative(base,file)
    require(!path.isAbsolute(rel)&&rel!=='..'&&!rel.startsWith('..'+path.sep),'Manifest escapes package root')
    const stat=fs.statSync(file)
    require(stat.isFile()&&stat.size<=65536,'Invalid manifest size')
    return readDocument(file,'renderer')
}

const common=['format','version','platform','architecture','implementation','library','dependencies']
const fields=['name','abi','entry','contract','configVersion','views','requires','failure']
function entry(submitted,named){
    return (submitted?'studioSubmitPass':'studioRenderPass')+(named?'ByName':'')
}
function declaration(m,named){
    const submitted=m.entry===entry(true,named)
    require((submitted||m.entry===entry(false,named))&&m.abi===1,'Incompatible render pass entry or ABI')
    require(token(m.name),'Invalid render pass name')
    require(version(m.contract)&&version(m.configVersion),'Invalid render pass contract or configuration version')
    require(m.failure==='reject','Unsupported render pass failure policy')
    exact(m.views,['mode','maxBatch','history'],'views')
    const {mode,maxBatch,history}=m.views
    require(['independent','single','batch'].includes(mode)&&typeof history==='boolean'&&
        version(maxBatch)&&maxBatch<=(mode==='batch'?32:1),'Invalid render pass view contract')
    require(Array.isArray(m.requires)&&m.requires.length<=64&&m.requires.every(s=>token(s,255))&&
        new Set(m.requires).size===m.requires.length,'Invalid or duplicate render pass requirement')
    if(submitted){
        const dx=m.requires.includes('D3D12_RESOURCE'),opaque=m.requires.includes('OPAQUE_WIN32_MEMORY')
        require(dx!==opaque&&dx===m.requires.includes('D3D12_FENCE')&&opaque===m.requires.includes('OPAQUE_WIN32_TIMELINE'),
            'Missing external memory or fence declaration, or mixed transports')
    }
}

function catalog(m){
    require(m?.format==='studio-render-pass'&&(m.version===1||m.version===2),'Unsupported render pass manifest')
    const named=m.version===2
    exact(m,common.concat(named?['passes']:fields),'render pass manifest')
    require(m.platform==='windows'&&m.architecture==='x64','Unsupported render pass platform or architecture')
    require(token(m.implementation),'Invalid render pass implementation')
    const passes=named?m.passes:[m],byName=new Map()
    require(Array.isArray(passes)&&passes.length>0,'Expected a nonempty render pass list')
    for(const pass of passes){
        if(named)exact(pass,fields,'pass')
        declaration(pass,named)
        require(!byName.has(pass.name),'Duplicate render pass '+pass.name)
        byName.set(pass.name,pass)
    }
    require(Array.isArray(m.dependencies)&&m.dependencies.length<=64,'Invalid render pass dependencies')
    const seen=new Set()
    for(const dep of [m.library,...m.dependencies]){
        const external=dep!==m.library&&dep&&Object.hasOwn(dep,'external')
        exact(dep,external?['file','sha256','external']:['file','sha256'],'binary')
        require(token(dep.file,128)&&dep.file.length>4&&dep.file.endsWith('.dll')&&
            portable(dep.file)&&!seen.has(dep.file.toLowerCase()),'Invalid or duplicate DLL name')
        seen.add(dep.file.toLowerCase())
        require(typeof dep.sha256==='string'&&dep.sha256.length===64&&!/[^a-f0-9]/.test(dep.sha256),'Invalid DLL digest')
        if(external)require(typeof dep.external==='string'&&/^[A-Z][A-Z0-9_]{0,63}$/.test(dep.external),
            'Invalid external runtime directory variable')
    }
    return {manifest:m,byName}
}

function select({byName},contract,configVersion,name){
    const pass=byName.get(name)
    require(pass,'Mismatched module name. Unknown render pass '+name)
    require(pass.contract===contract,'Mismatched module port contract')
    require(pass.configVersion===configVersion,'Mismatched module configuration version')
    return pass
}

// Single-pass v1 callers may omit the name. V2 never picks an implicit default.
export function describe(root,manifest,contract,configVersion,name){
    try{
        const list=catalog(document(root,manifest))
        const pass=select(list,contract,configVersion,name===undefined?list.manifest.name:name)
        return {...list.manifest,...pass}
    }catch(error){throw Error('Render pass '+String(manifest)+': '+error.message,{cause:error})}
}

export function checkPasses(program,programFile){
    const root=path.dirname(path.resolve(programFile))
    const pipelines=program.format==='studio-render-session'?program.pipelines:[{name:'main',graph:program}]
    const seen=new Map()
    for(const {name,graph} of pipelines)for(const step of graph.steps){
        if(step.op!=='external')continue
        const ext=step.extension
        try{
            let list=seen.get(ext.manifest)
            if(!list){
                list=catalog(document(root,ext.manifest))
                seen.set(ext.manifest,list)
            }
            const meta=select(list,ext.contract,ext.configVersion,ext.name)
            require(meta.entry===entry(ext.execution==='external',list.manifest.version===2),
                'Mismatched execution mode')
            for(const key of ['mode','maxBatch','history'])
                require(meta.views[key]===ext.views[key],'Mismatched module views.'+key)
        }catch(error){
            throw Error('Pipeline '+name+', step '+step.name+', pass '+ext?.name+
                ' ('+ext?.manifest+'): '+error.message,{cause:error})
        }
    }
}
