// Physical isolation catches type-only and runtime imports, Slang includes and
// compiler-side reads that a scan of import declarations alone would miss.
import assert from 'node:assert/strict'
import fs from 'node:fs'
import path from 'node:path'
import {fileURLToPath,pathToFileURL} from 'node:url'
import {spawnSync} from 'node:child_process'
import {createHash} from 'node:crypto'

const here=path.dirname(fileURLToPath(import.meta.url))
const root=path.resolve(here,'../..')
const workspace=path.resolve(process.env.FRAME_WORK??path.resolve(root,'../engine-work'))
const home=path.join(workspace,'authoring')
fs.mkdirSync(home,{recursive:true})
const [player,output]=process.argv.slice(2)
const tmp=output?path.resolve(output):fs.mkdtempSync(path.join(home,'public-sdk-'))
if(output)fs.mkdirSync(tmp)
const engine=path.join(tmp,'engine'),author=path.join(engine,'authoring')
const project=path.join(tmp,'separate project')
const dest=path.join(project,'scene.ir.json')
const digest=bytes=>createHash('sha256').update(bytes).digest('hex')
const read=f=>JSON.parse(fs.readFileSync(f,'utf8'))
function copy(file){
    assert(!file.startsWith('creation/')&&!file.startsWith('tests/'),file)
    const target=path.join(engine,file)
    fs.mkdirSync(path.dirname(target),{recursive:true})
    fs.copyFileSync(path.join(root,file),target)
}
function invoke(exe,args,ok=true){
    const result=spawnSync(exe,args,{cwd:project,encoding:'utf8',windowsHide:true,timeout:90000,
        env:{...process.env,FRAME_WORK:workspace,STUDIO_AUTHORING_OFFLINE:'1'}})
    if(result.error)throw result.error
    const report=result.stdout+result.stderr
    assert.equal(result.status,ok?0:1,report.slice(-3500))
    return report
}
try{
    // Only the production package, shared schema and offline source are staged.
    const manifest=read(path.join(root,'contracts/generated/manifest.json'))
    for(const file of ['contracts/generated/manifest.json','tools/bundle.py',
                        ...Object.keys(manifest.inputs),...Object.keys(manifest.outputs)])copy(file)
    for(const file of fs.readdirSync(path.join(root,'authoring'))){
        if(!/\.(mjs|ts|json)$/.test(file)||file.endsWith('.ir.json')||
           /^(studio|performance|motion|rig|companion)\.ts$/.test(file))continue
        copy('authoring/'+file)
    }
    for(const dir of ['shaders','authoring/generated','authoring/standard','authoring/kernels','authoring/scene'])
        fs.cpSync(path.join(root,dir),path.join(engine,dir),{recursive:true})
    const localCompiler=path.join(root,'authoring/node_modules/typescript')
    if(fs.existsSync(localCompiler)&&!fs.existsSync(path.join(home,'node_modules/typescript')))
        fs.cpSync(localCompiler,path.join(author,'node_modules/typescript'),{recursive:true})
    fs.mkdirSync(project)
    fs.copyFileSync(path.join(here,'public/Scene.ts'),path.join(project,'Scene.ts'))
    assert(!fs.existsSync(path.join(engine,'creation'))&&!fs.existsSync(path.join(author,'studio.ts')))
    const cli=path.join(author,'build.mjs')
    // The cold reader is part of the isolated SDK. A graph without selected
    // extensions must not look for an installed DLL or a pass directory.
    const {checkPasses}=await import(pathToFileURL(path.join(author,'pass-manifest.mjs')))
    checkPasses({format:'studio-renderer',steps:[]},dest)
    // The public declaration belongs to the SDK. Neither the native launcher
    // sources nor an alias injected by a running launcher are available here.
    assert(!fs.existsSync(path.join(engine,'tools/launcher')))
    fs.writeFileSync(path.join(project,'Project.ts'),[
        "import type {Project} from 'studio/launcher'",
        "import scene from './Scene.js'",
        "export default {program:scene,launch:{device:{headless:true}}} satisfies Project"
    ].join('\n'))
    invoke(process.execPath,[cli,'--types-only','--project-root',project,'Project.ts'])
    assert.deepEqual(fs.readdirSync(project).sort(),['Project.ts','Scene.ts'])
    const bake=[cli,'--project-root',project,'Scene.ts','--out',dest]
    invoke(process.execPath,bake)
    const bytes=fs.readFileSync(dest)
    const scene=read(dest)
    assert.equal(scene.tracks.length,7)
    assert.deepEqual(scene.views,['left','right'])
    assert.match(scene.shading.module,/^[0-9a-f]{64}$/)
    assert(!bytes.includes('studio:')&&!bytes.includes('.slang')&&!bytes.includes('creation/'))
    invoke(process.execPath,[...bake,'--check'])
    invoke(process.execPath,[cli,'--verify',dest])
    fs.writeFileSync(path.join(project,'Rejected.ts'),"import {checkWorld} from 'studio'\nexport default checkWorld\n")
    const rejected=invoke(process.execPath,bake.map(a=>a==='Scene.ts'?'Rejected.ts':a),false)
    assert.match(rejected,/Rejected\.ts\(1,9\): error TS(?:2459|2305): .*checkWorld/)
    assert.deepEqual(fs.readFileSync(dest),bytes)
    const report={ir:digest(bytes),shader:scene.shading.module,tracks:scene.tracks.length}
    if(player){
        const log=invoke(path.resolve(player),['--program',dest,'--frames','4','--fps','90','--rate','120',
            '--headless','--validate','--size','160x96','--shadow','256','--workers','2',
            '--capture',path.join(project,'shots'),'--shot',path.join(project,'stereo.png')])
        fs.writeFileSync(path.join(tmp,'player.log'),log)
        assert.match(log,/Vulkan errors=0 warnings=0/)
        assert.match(log,/rendered=4 presented=4/)
        const shots=path.join(project,'shots')
        const file=name=>{
            const matches=fs.readdirSync(shots,{recursive:true}).filter(f=>path.basename(f)===name)
            assert.equal(matches.length,1,name)
            return fs.readFileSync(path.join(shots,matches[0]))
        }
        report.left=digest(file('left.png'))
        report.right=digest(file('right.png'))
        assert.notEqual(report.left,report.right)
        report.linear=digest(file('linear.exr'))
    }
    fs.writeFileSync(path.join(tmp,'verified.json'),JSON.stringify(report,null,2)+'\n')
    console.log('public SDK, separate project, negative types, rejected replacement, native playback',report)
}finally{
    if(!output&&path.dirname(tmp)===home&&path.basename(tmp).startsWith('public-sdk-'))
        fs.rmSync(tmp,{recursive:true,force:true})
}
