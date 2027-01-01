#!/usr/bin/env node
// Trusted TypeScript runs once, before the native process owns the frame loop.
import fs from 'node:fs'
import path from 'node:path'
import {fileURLToPath} from 'node:url'
import {createHash} from 'node:crypto'
import {spawnSync} from 'node:child_process'
import checks from '../../authoring/generated/checks.cjs'
import {buildProject} from '../../authoring/build.mjs'
import {rendererBytes} from '../../authoring/domain.mjs'

const caller=process.cwd()
const fileInputs=new Set(['input.bindings','input.commandReplay','scene.avatar','scene.shaders'])
const here=path.dirname(fileURLToPath(import.meta.url))
const engine=path.resolve(here,'../..')
const work=path.resolve(process.env.FRAME_WORK||path.join(engine,'..','engine-work'))
const help=`node tools/launcher/launch.mjs PROJECT.ts [--bin DIR] [--out NEW_DIR] [--prepare]
  [--asset NAME=FILE] [--set --FLAG[=VALUE]] [--unset --FLAG]
--prepare checks the native launch and DLL registrations without opening a device.
Replay with studio_host.exe NEW_DIR/launch.json. Input projects and DLLs must be trusted.`
const require=(ok,message)=>{if(!ok)throw new Error(message)}
const hash=data=>createHash('sha256').update(data).digest('hex')
const text=s=>typeof s==='string'&&s.length>0&&!/[\0\r\n]/.test(s)
const record=x=>typeof x==='object'&&x!==null&&!Array.isArray(x)

function parse(args){
    const config={assets:[],overrides:new Map()}
    for(let i=0;i<args.length;i++){
        const arg=args[i]
        const next=()=>{
            const s=args[++i]
            require(text(s),'Missing value for '+arg)
            return s
        }
        if(arg==='--asset')config.assets.push(next())
        else if(arg==='--set'||arg==='--unset'){
            const spec=next(),split=spec.indexOf('=')
            const key=split<0?spec:spec.slice(0,split)
            require(split<0||arg==='--set','--unset takes only a flag')
            require(!config.overrides.has(key),'Repeated override '+key)
            config.overrides.set(key,split<0?arg==='--set':spec.slice(split+1))
        }else{
            const key=arg.startsWith('-')?arg.slice(2):'entry'
            require(arg==='--bin'||arg==='--out'||arg==='--prepare'||!arg.startsWith('-'),'Unknown option '+arg)
            require(!Object.hasOwn(config,key),'Repeated '+key)
            config[key]=key==='prepare'?true:path.resolve(key==='entry'?arg:next())
        }
    }
    require(config.entry,help)
    return config
}

// Do not reproduce the native list of flags, arities, ranges or conflicts.
// Keep both sides of an override so that an explicit default remains visible.
function options(project,cli,info){
    const result=Object.create(null)
    const names=new Map(info.map(x=>[x.flag,x]))
    function set(key,source,value){
        require(names.has(key),'Invalid or reserved option '+key)
        require(typeof value==='boolean'||Number.isFinite(value)||text(value),'Invalid value for '+key)
        const fields=result[key]??={}
        fields[source]=typeof value==='number'?String(value):value
    }
    for(const field of info){
        if(field.negative)continue
        const [section,key]=field.name.split('.')
        const value=project[section]?.[key]
        if(value===undefined)continue
        if(field.opposite)set(value?field.flag:field.opposite,'project',true)
        else if(field.kind==='extent')set(field.flag,'project',value.width+'x'+value.height)
        else set(field.flag,'project',value)
    }
    for(const [key,value] of cli){
        const opposite=names.get(key)?.opposite
        if(opposite&&value!==false&&!cli.has(opposite)&&result[opposite])set(opposite,'cli',false)
        // CLI file inputs belong to the caller. The staging directory is
        // newly created and has no copies of these files during --prepare.
        const input=fileInputs.has(names.get(key)?.name)
        set(key,'cli',input&&text(value)?fs.realpathSync.native(path.resolve(caller,value)):value)
    }
    return result
}

function select(project,root,cli,request,sdk){
    require(record(project)&&Object.hasOwn(project,'program')&&
        Object.keys(project).every(k=>['program','modules','launch','surfaces','solver'].includes(k)),'Expected a Project export')
    const startup=sdk.launch(project.launch===undefined?{}:project.launch)
    request.options=options(startup,cli,sdk.launchInfo)
    if(startup.events!==undefined)request.events=startup.events
    if(project.surfaces!==undefined){
        const check=checks.checkHostSurfaces
        require(check(project.surfaces),'Invalid project.surfaces '+JSON.stringify(check.errors))
        request.surfaces=project.surfaces
    }
    const seen=new Set()
    function projectFile(file,suffix){
        require(text(file)&&file.toLowerCase().endsWith(suffix)&&!path.isAbsolute(file)&&
            !file.includes(':')&&!file.split(/[\\/]/).includes('..'),'Expected project-relative file'+(suffix?' ending in '+suffix:''))
    }
    function fingerprint(file,limit){
        const info=fs.statSync(file,{bigint:true})
        require(info.isFile()&&info.size>0&&info.size<=limit,'Invalid input '+file)
        const key=info.dev+':'+info.ino
        require(!seen.has(key),'Duplicate input '+file)
        seen.add(key)
        return hash(fs.readFileSync(file))
    }
    function input(file,suffix,limit=256n*1024n*1024n){
        projectFile(file,suffix)
        const full=fs.realpathSync(path.join(root,file)),rel=path.relative(root,full)
        require(!path.isAbsolute(rel)&&rel.split(path.sep)[0]!=='..','Input escapes project directory')
        return {file:rel,sha256:fingerprint(full,limit)}
    }
    // Keep both origin values for diagnostics. Hash only the selected input.
    // A disabled project tape need not exist on the operator's computer.
    const tape=request.options[sdk.launchInfo.find(f=>f.name==='input.commandReplay').flag]
    if(tape?.project!==undefined&&tape.cli!==undefined)projectFile(tape.project,'')
    const selected=tape?.cli??tape?.project
    if(selected){
        require(text(selected),'Missing value for --command-replay')
        const limit=32n*1024n*1024n
        request.commandReplaySha256=tape.cli!==undefined?fingerprint(selected,limit):input(selected,'',limit).sha256
    }
    const modules=project.modules===undefined?[]:project.modules
    require(Array.isArray(modules),'Expected project.modules')
    request.modules=modules.map(file=>input(file,'.dll'))
    if(project.solver!==undefined){
        const solver=project.solver
        if(solver==='none'||solver==='physx')request.solver=solver
        else {
            require(record(solver)&&Object.keys(solver).length===1&&Object.hasOwn(solver,'module'),
                'Expected project.solver to select none, physx or a single module')
            request.solver=input(solver.module,'.dll')
        }
    }
    if(typeof project.program==='string'){
        request.program=input(project.program,'.ir.json',BigInt(rendererBytes))
        return path.join(root,request.program.file)
    }
    return project.program
}

function launch({entry,bin,out,prepare,overrides,assets}){
    const start=performance.now()
    const host=fs.realpathSync(path.join(bin??path.join(work,'build/studio/bin'),'studio_host.exe'))
    const source=fs.realpathSync(entry),project=path.dirname(source)
    const parent=out?path.dirname(out):path.join(work,'launch')
    require(!out||!fs.existsSync(out),'Launch output already exists')
    fs.mkdirSync(parent,{recursive:true})
    const stage=fs.mkdtempSync(path.join(parent,'run-'))
    let published=false
    try{
        const manifest=fs.readFileSync(path.join(engine,'contracts/generated/manifest.json'),'utf8')
        const request={contracts:hash(manifest.replaceAll('\r\n','\n')),project}
        const ir=path.join(stage,'program.ir.json')
        buildProject({entry:source,out:ir,assets,
            select:(value,sdk)=>select(value,project,overrides,request,sdk)})
        if(!request.program)request.program={sha256:hash(fs.readFileSync(ir))}
        const name='launch.json'
        const payload=JSON.stringify(request,null,2)+'\n'
        require(Buffer.byteLength(payload)<=1024*1024,'Launch receipt exceeds 1 MiB')
        fs.writeFileSync(path.join(stage,name),payload,{flag:'wx'})
        const invoke=(folder,flags)=>{
            const result=spawnSync(host,[...flags,path.join(folder,name)],{stdio:'inherit',windowsHide:true})
            if(result.error)throw result.error
            if(result.signal)throw new Error('Native host interrupted by '+result.signal)
            return result.status
        }
        const ready=performance.now()
        if(prepare){
            const code=invoke(stage,['--check'])
            if(code!==0)return code
        }
        if(out)fs.renameSync(stage,out)
        published=true
        const folder=out??stage
        console.log('launcher '+JSON.stringify({host,request:path.join(folder,name),
            authoring_ms:ready-start,prepare_ms:performance.now()-ready}))
        return prepare?0:invoke(folder,[])
    }finally{
        if(!published&&path.dirname(stage)===parent&&path.basename(stage).startsWith('run-'))
            fs.rmSync(stage,{recursive:true,force:true})
    }
}

try{
    const args=process.argv.slice(2)
    if(args.length===1&&args[0]==='--help')console.log(help)
    else process.exitCode=launch(parse(args))
}catch(e){
    console.error('Launcher failed. '+(e instanceof Error?e.message:String(e)))
    process.exitCode=2
}
