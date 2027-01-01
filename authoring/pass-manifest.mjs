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

function validate(m,contract,configVersion){
    exact(m,['format','version','name','abi','entry','contract','configVersion','platform','architecture',
        'implementation','library','dependencies','views','requires','failure'],'render pass manifest')
    require(m.format==='studio-render-pass'&&m.version===1,'Unsupported render pass manifest')
    require(m.platform==='windows'&&m.architecture==='x64','Unsupported render pass platform or architecture')
    require((m.entry==='studioRenderPass'||m.entry==='studioSubmitPass')&&m.abi===1,'Incompatible render pass entry or ABI')
    require(token(m.name)&&token(m.implementation),'Invalid render pass name or implementation')
    require(version(contract)&&m.contract===contract,'Incompatible port contract')
    require(version(configVersion)&&m.configVersion===configVersion,'Incompatible configuration version')
    require(m.failure==='reject','Unsupported render pass failure policy')
    exact(m.views,['mode','maxBatch','history'],'views')
    const {mode,maxBatch,history}=m.views
    require(['independent','single','batch'].includes(mode)&&typeof history==='boolean'&&
        version(maxBatch)&&maxBatch<=(mode==='batch'?32:1),'Invalid render pass view contract')
    require(Array.isArray(m.requires)&&m.requires.length<=64&&m.requires.every(s=>token(s,255))&&
        new Set(m.requires).size===m.requires.length,'Invalid or duplicate render pass requirement')
    if(m.entry==='studioSubmitPass'){
        const dx=m.requires.includes('D3D12_RESOURCE'),opaque=m.requires.includes('OPAQUE_WIN32_MEMORY')
        require(dx!==opaque&&dx===m.requires.includes('D3D12_FENCE')&&opaque===m.requires.includes('OPAQUE_WIN32_TIMELINE'),
            'Missing external memory or fence declaration, or mixed transports')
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
    return m
}

export function describe(root,manifest,contract,configVersion){
    try{return validate(document(root,manifest),contract,configVersion)}
    catch(error){throw Error('Render pass '+String(manifest)+': '+error.message,{cause:error})}
}

export function checkPasses(program,document){
    const root=path.dirname(path.resolve(document))
    const pipelines=program.format==='studio-render-session'?program.pipelines:[{name:'main',graph:program}]
    const seen=new Map()
    for(const {name,graph} of pipelines)for(const step of graph.steps){
        if(step.op!=='external')continue
        const ext=step.extension
        try{
            let meta=seen.get(ext.manifest)
            if(!meta){
                meta=describe(root,ext.manifest,ext.contract,ext.configVersion)
                seen.set(ext.manifest,meta)
            }
            for(const key of ['name','contract','configVersion'])
                require(meta[key]===ext[key],'Mismatched module '+key)
            require(meta.entry===(ext.execution==='external'?'studioSubmitPass':'studioRenderPass'),
                'Mismatched execution mode')
            for(const key of ['mode','maxBatch','history'])
                require(meta.views[key]===ext.views[key],'Mismatched module views.'+key)
        }catch(error){
            throw Error('Pipeline '+name+', step '+step.name+', pass '+ext?.name+
                ' ('+ext?.manifest+'): '+error.message,{cause:error})
        }
    }
}
