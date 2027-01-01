#!/usr/bin/env node
// The player consumes only *.ir.json. This CLI executes trusted authoring code.
import fs from 'node:fs'
import path from 'node:path'
import {fileURLToPath} from 'node:url'
import {createRequire} from 'node:module'
import {spawnSync} from 'node:child_process'
import {randomUUID} from 'node:crypto'
import {diagnostics} from './diagnostics.mjs'
import {isRenderer,readDocument} from './domain.mjs'
import {checkGenerated} from '../contracts/check.mjs'

const standalone=process.argv[1]&&path.resolve(process.argv[1])===fileURLToPath(import.meta.url)&&
    ['--runtime','--renderer'].includes(process.argv[2])
const {computeCompiler}=standalone?{}:await import('./compute.mjs')
const {stageLibrary}=standalone?{}:await import('./shaders.mjs')

const here=path.dirname(fileURLToPath(import.meta.url))
const engine=path.resolve(here,'..')
const work=path.resolve(process.env.FRAME_WORK||path.join(engine,'..','engine-work'),'authoring')
const packageFile=path.join(here,'package.json')
const pin=JSON.parse(fs.readFileSync(packageFile,'utf8')).devDependencies.typescript
const require=createRequire(import.meta.url)
function run(exe,args,cwd){
    const child=spawnSync(exe,args,{cwd,stdio:'inherit',windowsHide:true})
    if(child.error)throw child.error
    if(child.status!==0)throw new Error(path.basename(exe)+' failed with code '+child.status)
}
function compiler(){
    function installed(root){
        const pkg=path.join(root,'node_modules','typescript','package.json')
        const bin=path.join(path.dirname(pkg),'bin','tsc')
        return fs.existsSync(pkg)&&fs.existsSync(bin)&&JSON.parse(fs.readFileSync(pkg,'utf8')).version===pin?bin:null
    }
    for(const base of [work,here]){
        const found=installed(base)
        if(found)return found
    }
    // Never choose a global tsc. Keep an isolated installation for this lockfile.
    const isolated=path.join(work,'compiler-'+pin)
    const found=installed(isolated)
    if(found)return found
    if(process.env.STUDIO_AUTHORING_OFFLINE==='1')
        throw new Error('offline mode: missing local TypeScript '+pin+'; install with npm ci --prefix authoring --ignore-scripts')
    fs.mkdirSync(isolated,{recursive:true})
    for(const file of ['package.json','package-lock.json'])fs.copyFileSync(path.join(here,file),path.join(isolated,file))
    const args=['ci','--ignore-scripts','--no-audit','--no-fund','--cache',path.join(work,'npm-cache')]
    const localNpm=path.join(path.dirname(process.execPath),'node_modules','npm','bin','npm-cli.js')
    if(fs.existsSync(localNpm))run(process.execPath,[localNpm,...args],isolated)
    else if(process.platform!=='win32')run('npm',args,isolated)
    else throw new Error('npm not found beside node.exe; install with npm ci --prefix authoring --ignore-scripts')
    const built=installed(isolated)
    if(!built)throw new Error('locked TypeScript '+pin+' unavailable')
    return built
}
function inside(root,file){
    const rel=path.relative(root,file)
    return rel!=='..'&&!rel.startsWith('..'+path.sep)&&!path.isAbsolute(rel)
}
function input(name,root){
    const file=fs.realpathSync(path.resolve(name))
    if(!inside(root,file)||!file.endsWith('.ts')||file.endsWith('.d.ts')||!fs.statSync(file).isFile())
        throw new Error('expected an authoring .ts entry below '+root)
    return file
}
function parse(argv){
    let check=false,out=null,verify=null,types=false,embed=null,project=null,bindingFile=false
    const names=[],assets=new Map()
    for(let i=0;i<argv.length;i++){
        const arg=argv[i]
        if(arg==='--check')check=true
        else if(arg==='--bindings'){
            if(bindingFile)throw Error('Expected one --bindings')
            bindingFile=true
        }
        else if(arg==='--types-only')types=true
        else if(arg==='--asset'){
            const spec=argv[++i]??'',at=spec.indexOf('='),key=spec.slice(0,at)
            if(at<1||!/^[a-zA-Z][a-zA-Z0-9_-]*$/.test(key)||assets.has(key))throw new Error('Expected unique --asset name=path')
            const file=fs.realpathSync(spec.slice(at+1))
            const stat=fs.statSync(file)
            if(!stat.isFile()||stat.size>128*1024*1024)throw new Error('Expected a text asset up to 128 MiB')
            assets.set(key,file)
        }
        else if(arg==='--embed-sampling')embed=path.resolve(argv[++i])
        else if(arg==='--project-root'){
            if(project)throw new Error('Expected one --project-root')
            project=fs.realpathSync(argv[++i])
            if(!fs.statSync(project).isDirectory())throw new Error('Expected project directory')
        }
        else if(arg==='--out')out=path.resolve(argv[++i])
        else if(arg==='--verify')verify=path.resolve(argv[++i])
        else if(arg.startsWith('-'))throw new Error('unknown option '+arg)
        else names.push(arg)
    }
    if(project&&!out&&!types)throw new Error('--project-root requires --out or --types-only')
    if(project&&types&&!names.length)throw new Error('--project-root --types-only requires .ts entries')
    const files=names.map(name=>input(name,project??engine))
    if(verify&&(files.length||check||out||types))throw new Error('--verify accepts a single raw IR file')
    if(bindingFile&&(!out?.endsWith('.bindings.json')||files.length!==1||types))
        throw new Error('--bindings requires one .ts source and a *.bindings.json output')
    if(!bindingFile&&out&&(!out.endsWith('.ir.json')||files.length!==1||types))
        throw new Error('--out requires one .ts source and an *.ir.json output')
    if(embed&&(files.length||check||verify||out||types||!embed.endsWith('.inc')))
        throw new Error('--embed-sampling requires a standalone .inc target')
    if(!embed&&!verify&&!files.length)files.push(
        ...['studio.ts','motion.ts','performance.ts','examples/locomotion.ts',
            'examples/locomotion-companion.ts','examples/expressions.ts',
            'examples/expressions-companion.ts'].map(file=>path.join(here,file))
    )
    return {check,out,files,verify,types,assets,embed,project,bindingFile}
}
function publish(filename,bytes) {
    if(fs.existsSync(filename)&&fs.readFileSync(filename,'utf8')===bytes)return 'unchanged'
    fs.mkdirSync(path.dirname(filename),{recursive:true})
    const staging=filename+'.'+randomUUID()+'.ir.tmp'
    try {
        fs.writeFileSync(staging,bytes,{flag:'wx'})
        fs.renameSync(staging,filename)
    } finally {
        if(fs.existsSync(staging))fs.unlinkSync(staging)
    }
    return 'published'
}
function build({check,out,files,verify,types,assets,embed,project,bindingFile},adapter) {
    fs.mkdirSync(work,{recursive:true})
    const tsc=compiler()
    const stage=fs.mkdtempSync(path.join(work,'ts-build-'))
    const locations=diagnostics(engine,tsc)
    try{
        const config=path.join(stage,'tsconfig.json'),js=path.join(stage,'js')
        // One tsc program and one SDK module instance, even if project and SDK
        // are on different drives. The links live only inside this private stage.
        let rootDir=engine,entries=files,sdkFile=path.join(here,'sdk.ts')
        if(project&&!inside(engine,project)){
            rootDir=stage
            for(const [name,dir] of Object.entries({engine,project}))
                fs.symlinkSync(dir,path.join(stage,name),'junction')
            entries=files.map(file=>path.join(stage,'project',path.relative(project,file)))
            sdkFile=path.join(stage,'engine','authoring','sdk.ts')
        }
        const graphics=path.join(path.dirname(sdkFile),'stage.ts')
        fs.writeFileSync(path.join(stage,'package.json'),'{"type":"commonjs"}')
        fs.writeFileSync(config,JSON.stringify({
            // Resolve both public imports through the same physical or staged SDK.
            extends:path.join(path.dirname(sdkFile),'tsconfig.json'),
            compilerOptions:{rootDir,outDir:js,sourceMap:true,noEmit:types===true},
            include:[],files:[sdkFile,graphics,...entries]
        }))
        run(process.execPath,[tsc,'--project',config,'--pretty','false'],stage)
        if(types){console.log('TypeScript '+pin+' strict checks passed');return}
        const compiled=file=>path.join(js,path.relative(rootDir,file).slice(0,-3)+'.js')
        const library=stageLibrary(work,require(compiled(graphics)).stageTemplates)
        if(adapter?.library)return library
        const sdkPath=compiled(sdkFile)
        // TypeScript paths do not rewrite CommonJS requires. Route every entry
        // to the same loaded SDK, including when no project root was supplied.
        const modules=path.join(js,'node_modules')
        fs.mkdirSync(modules,{recursive:true})
        fs.writeFileSync(path.join(modules,'studio.js'),'module.exports=require('+JSON.stringify(sdkPath)+')')
        const generated=path.join(path.dirname(sdkPath),'generated')
        fs.mkdirSync(generated,{recursive:true})
        fs.copyFileSync(path.join(here,'generated','checks.cjs'),path.join(generated,'checks.cjs'))
        const sdk=require(sdkPath)
        const compute=computeCompiler(work,project,assets)
        globalThis[Symbol.for('studio.computeCompiler')]=compute.compile
        if(embed){
            // The CLI preset is an ordinary TS program baked during the build.
            // No shader compiler, JS engine or source file ships with the player.
            const k=sdk.samplePhysics()
            const data=compute.code(k.module)
            const words=Array.from({length:data.length/4},(_,i)=>'0x'+data.readUInt32LE(4*i).toString(16))
            const rows=[]
            for(let i=0;i<words.length;i+=8)rows.push('    '+words.slice(i,i+8).join(', ')+',')
            publish(embed,['// Generated by authoring/build.mjs from the TS sampling preset.',
                'constexpr char defaultSpec[]='+JSON.stringify(JSON.stringify(k))+';',
                'constexpr uint32_t defaultModule[]={',...rows,'};',''].join('\n'))
            return
        }
        const describe=ir=>ir.nodes?ir.nodes.length+' nodes, '+ir.timeline.length+' hand keys, '+(ir.tracks?.length??0)+' tracks'
            :ir.compute.buffers.length+' buffers, '+ir.compute.steps.length+' steps'
        function verifyFile(verify){
            const raw=readDocument(verify,adapter?'project':'scene')
            if(adapter&&isRenderer(raw)){
                // A project may refer to a separately published graph. Reuse
                // the independent renderer verifier, including shader digests.
                run(process.execPath,[fileURLToPath(import.meta.url),'--renderer','--verify',verify],stage)
                return
            }
            const result=sdk.validatePublished(raw)
            if(result.shading){
                if(!result.shading.module)throw Error('Expected a published shader module')
                library.bake(result.shading,verify,project)
            }
            compute.install(result.compute,verify,true,sdk.validateCompute,result.presentation?.transform)
            console.log('verified',verify,describe(result))
        }
        if(verify)return locations.run(verify,()=>verifyFile(verify))
        globalThis[Symbol.for('studio.textAsset')]=key=>{
            if(!assets.has(key))throw new Error('Missing --asset '+key+'=path')
            return fs.readFileSync(assets.get(key),'utf8')
        }
        // A project may wrap a typed program in cold host settings or select
        // an existing IR. Both cases use the ordinary validator and installer.
        const programs=entries.map((entry,i)=>locations.run(files[i],()=>require(compiled(entry)).default))
        if(adapter){
            programs[0]=locations.run(files[0],()=>adapter.select(programs[0],sdk))
            if(typeof programs[0]==='string')return locations.run(programs[0],()=>verifyFile(programs[0]))
        }
        // Every entry has to compile and validate before replacing any artifact.
        const artifacts=files.map((file,i)=>locations.run(file,()=>{
            if(bindingFile){
                const {format,version,...input}=programs[i]
                if(format!=='studio-renderer-bindings'||version!==1)throw Error('Expected Renderer bindings')
                const bytes=JSON.stringify(sdk.bindings(input),null,2)+'\n'
                return {dest:out,bytes,note:'Renderer bindings'}
            }
            const spec=sdk.validateDocument(programs[i])
            const dest=out||file.slice(0,-3)+'.ir.json'
            const authored=spec.shading?{...spec,shading:library.bake(spec.shading,dest,project,check)}:spec
            const ir=authored.compute?{...authored,compute:compute.pack(authored.compute)}:authored
            const bytes=JSON.stringify(ir,null,2)+'\n'
            sdk.validatePublished(JSON.parse(bytes))
            compute.install(ir.compute,dest,check,sdk.validateCompute,ir.presentation?.transform)
            return {dest,bytes,note:describe(ir)}
        }))
        for(const {dest,bytes,note} of artifacts){
            // Git may check a text IR out with CRLF. Compare the serialized
            // text without accepting other whitespace or content changes.
            if(check&&(!fs.existsSync(dest)||fs.readFileSync(dest,'utf8').replaceAll('\r\n','\n')!==bytes))
                throw new Error('stale IR '+dest)
            console.log(check?'matched':publish(dest,bytes),path.relative(engine,dest),note)
        }
    }finally{
        locations.close()
        if(path.dirname(stage)===work&&path.basename(stage).startsWith('ts-build-')){
            for(const name of ['engine','project']){
                const link=path.join(stage,name)
                if(fs.lstatSync(link,{throwIfNoEntry:false})?.isSymbolicLink())fs.unlinkSync(link)
            }
            fs.rmSync(stage,{recursive:true,force:true})
        }
    }
}
export function buildProject({entry,out,assets,select}){
    checkGenerated()
    const args=['--project-root',path.dirname(entry),'--out',out,entry,...assets.flatMap(a=>['--asset',a])]
    build(parse(args),{select})
}
export function sceneCompiler(){
    return build({files:[]},{library:true})
}
if(process.argv[1]&&path.resolve(process.argv[1])===fileURLToPath(import.meta.url))try{
    checkGenerated()
    const args=process.argv.slice(2)
    if(args.length===1&&args[0]==='--types-only'){
        run(process.execPath,[compiler(),'--project',path.join(here,'tsconfig.json'),'--noEmit','--pretty','false'],here)
        console.log('TypeScript '+pin+' strict application checks passed')
    }else if(args.length===2&&args[0]==='--scene-default')sceneCompiler().defaults(path.resolve(args[1]))
    else if(args[0]==='--scene-ports'&&(args.length===1||args.length===2&&args[1]==='--check'))
        sceneCompiler().generatePorts(args.length===2)
    else if(standalone){
        const {buildDomain}=await import('./domain.mjs')
        await buildDomain(args,{work,engine,here,compiler,run,publish,input})
    }else build(parse(args))
}catch(e){
    console.error(e instanceof Error ? e.message : String(e))
    process.exitCode=1
}
