// Both SDK entry points use the pinned TypeScript compiler and publication
// transaction of the application builder. Only the chosen SDK is typechecked.
import path from 'node:path'
import {diagnostics} from './diagnostics.mjs'
import fs from 'node:fs'
import {createRequire} from 'node:module'
const require=createRequire(import.meta.url)
const actual=file=>fs.existsSync(file)?fs.realpathSync.native(file):path.resolve(file)

export const rendererBytes=128*1024*1024
export const isRenderer=data=>data?.format==='studio-renderer'||data?.format==='studio-render-session'
const programBytes=32*1024*1024-1

// JSON.parse normally keeps the last occurrence. Reject duplicated names
// (including escaped spellings) with the same limits as native admission.
export function readDocument(file,domain){
    const scene=domain==='scene',runtime=domain==='runtime'
    const size=fs.statSync(file).size
    const limit=scene?programBytes:runtime?64*1024*1024:rendererBytes
    if(!size||size>limit)throw Error('Invalid document size')
    const text=fs.readFileSync(file,'utf8')
    const data=JSON.parse(text),stack=[]
    // Project references select their domain from the IR itself. Keep the
    // original scene and compute limits, including in --prepare mode.
    if(domain==='project'&&size>programBytes&&!isRenderer(data))throw Error('Invalid document size')
    for(let i=0;i<text.length;++i){
        switch(text[i]){
            case '[':case '{':
                if(stack.length>=(runtime?4:31))throw Error('Excessive document nesting')
                stack.push(new Set())
                break
            case ']':case '}':stack.pop();break
            case '"':{
                const start=i
                while(text[++i]!=='"')if(text[i]==='\\')++i
                let end=i+1
                while(/\s/.test(text[end]))++end
                if(text[end]!==':')break
                const key=JSON.parse(text.slice(start,i+1)),keys=stack.at(-1)
                if(keys.has(key))throw Error('Duplicate property '+key)
                keys.add(key)
            }
        }
    }
    return data
}

export async function buildDomain(args,{work,engine,here,compiler,run,publish,input}){
    const domain=args.shift().slice(2)
    const names=[]
    let out,verify,manifest,check=false,types=false,emit,project
    for(let i=0;i<args.length;i++){
        const a=args[i]
        if(a==='--out')out=path.resolve(args[++i])
        else if(a==='--verify')verify=path.resolve(args[++i])
        else if(a==='--shaders'&&domain==='renderer')manifest=path.resolve(args[++i])
        else if(a==='--emit-bindings'&&domain==='renderer')emit=path.resolve(args[++i])
        else if(a==='--check')check=true
        else if(a==='--types-only')types=true
        else if(a==='--project-root'&&domain==='renderer'){
            if(project)throw Error('Expected one --project-root')
            project=fs.realpathSync(path.resolve(args[++i]))
            if(!fs.statSync(project).isDirectory())throw Error('Expected a project directory')
        }
        else if(!a.startsWith('-'))names.push(a)
        else throw Error('Unexpected argument '+a)
    }
    if(project&&(verify||!types&&!out))throw Error('--project-root requires --out or --types-only')
    const entries=names.map(name=>input(name,project||engine))
    if(entries.length>1&&(!types||out||check||verify))
        throw Error('Multiple entries require --types-only without publishing')
    const entry=entries[0]
    const templates=domain==='renderer'&&(out||verify)&&path.basename(out||verify)==='templates.json'
    if(verify?(entry||out||check||types||emit||manifest):!entry||out&&!out.endsWith('.ir.json')&&!templates)
        throw Error('Expected a TS entry and optional --out file.ir.json, or --verify file.ir.json')
    const renderer=domain==='renderer'
    const checks=require(path.join(here,'generated',domain,'checks.cjs'))
    const session=path.join(here,'session.ts')
    const sdk=path.join(here,domain+'.ts')
    const dest=verify||out||entry.slice(0,-3)+'.ir.json'
    fs.mkdirSync(work,{recursive:true})
    const stage=fs.mkdtempSync(path.join(work,domain+'-build-'))
    const tsc=compiler(),locations=diagnostics(engine,tsc)
    try{
        const js=path.join(stage,'js'),config=path.join(stage,'tsconfig.json')
        const source=path.join(stage,'engine')
        fs.symlinkSync(engine,source,'junction')
        const map=file=>path.join(source,path.relative(engine,file))
        // Map both roots into this private compilation directory. Imports of
        // the public SDK and local wrappers resolve to one module instance.
        const foreign=project&&entries.some(file=>path.relative(engine,file).split(path.sep)[0]==='..'||
            path.isAbsolute(path.relative(engine,file)))
        const projectRoot=path.join(stage,'project')
        if(foreign)fs.symlinkSync(project,projectRoot,'junction')
        const selected=file=>foreign&&entries.includes(file)?path.join(projectRoot,path.relative(project,file)):map(file)
        const compiled=file=>path.join(js,path.relative(stage,selected(file)).slice(0,-3)+'.js')
        let shaders,bindings,checkPasses
        // Reflection is needed for type checking. Keep its public binding file
        // untouched until the author program and the renderer agree.
        const stageBindings=(file,source)=>{bindings={file,source}}
        const publishBindings=()=>{if(bindings)publish(bindings.file,bindings.source)}
        if(renderer){
            const {shaderPackage}=await import('./renderer-build.mjs')
            ;({checkPasses}=await import('./pass-manifest.mjs'))
            if(emit&&entries.some(file=>actual(emit)===actual(file)))throw Error('Bindings would replace the TS entry')
            shaders=shaderPackage({manifest,dest,stage,check,verify,publish:stageBindings,emit,work})
        }
        const files=[map(sdk),...(renderer?[map(session)]:[]),...entries.map(selected)]
        fs.writeFileSync(config,JSON.stringify({
            extends:path.join(here,'tsconfig.json'),compilerOptions:{
                rootDir:stage,outDir:js,sourceMap:true,noEmit:types,paths:renderer?{'studio/shaders':[path.join(stage,'shaders.ts')],
                    'studio/renderer':[map(sdk)],'studio/session':[map(session)]}:{}
            },include:[],files:[...files,map(path.join(here,'generated',domain,'wire.ts')),
                ...(shaders&&!verify?[path.join(stage,'shaders.ts')]:[])]
        }))
        fs.writeFileSync(path.join(stage,'package.json'),'{"type":"commonjs"}')
        run(process.execPath,[tsc,'--project',config,'--pretty','false'],stage)
        if(types){
            publishBindings()
            console.log('Checked',entries.length,domain,'TypeScript entries')
            return
        }
        if(shaders&&!verify){
            const folder=path.join(js,'node_modules','studio')
            fs.mkdirSync(folder,{recursive:true})
            fs.copyFileSync(path.join(js,'shaders.js'),path.join(folder,'shaders.js'))
            for(const file of [sdk,session])
                fs.writeFileSync(path.join(folder,path.basename(file,'.ts')+'.js'),
                    'module.exports=require('+JSON.stringify(compiled(file))+')')
        }
        return locations.run(verify||entry,()=>{
            const program=verify?readDocument(dest,domain):require(compiled(entry)).default
            if(templates){
                shaders.installTemplates(program)
                const bytes=JSON.stringify(program,null,2)+'\n'
                if(check&&fs.readFileSync(dest,'utf8').replaceAll('\r\n','\n')!==bytes)
                    throw Error('Stale templates '+dest)
                publishBindings()
                console.log(verify||check?'verified':publish(dest,bytes),'shader templates',dest)
                return
            }
            const multi=renderer&&program?.format==='studio-render-session'
            const root=multi?'RenderSession':renderer?'RendererIR':'RuntimeIR'
            const validate=checks['check'+root]
            locations.schema(validate,program,root)
            const api=require(compiled(sdk))
            if(multi)require(compiled(session)).validateSession(program)
            else if(renderer)api.validateRenderer(program)
            else api.validateRuntime(program)
            if(renderer)checkPasses(program,dest)
            if(multi)for(const p of program.pipelines)shaders.install(p.graph)
            else if(shaders)shaders.install(program)
            const bytes=JSON.stringify(program,null,2)+'\n'
            if(!verify&&check&&fs.readFileSync(dest,'utf8').replaceAll('\r\n','\n')!==bytes)
                throw Error('stale IR '+dest)
            publishBindings()
            console.log(verify||check?'verified':publish(dest,bytes),domain,dest)
        })
    }finally{
        locations.close()
        const source=path.join(stage,'engine')
        if(fs.lstatSync(source,{throwIfNoEntry:false})?.isSymbolicLink())fs.unlinkSync(source)
        const projectLink=path.join(stage,'project')
        if(fs.lstatSync(projectLink,{throwIfNoEntry:false})?.isSymbolicLink())fs.unlinkSync(projectLink)
        fs.rmSync(stage,{recursive:true,force:true})
    }
}
