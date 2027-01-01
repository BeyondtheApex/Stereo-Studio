// Check the whole SDK with its locked compiler. Only the renderer libraries
// import application-specific declarations produced by Slang reflection.
import assert from 'node:assert/strict'
import fs from 'node:fs'
import path from 'node:path'
import {fileURLToPath} from 'node:url'
import {spawnSync} from 'node:child_process'

const root=path.resolve(path.dirname(fileURLToPath(import.meta.url)),'../..')
const sdk=path.join(root,'authoring')
const settings=JSON.parse(fs.readFileSync(path.join(sdk,'tsconfig.json'),'utf8'))
const launch=path.join(root,'tests/launcher')
function run(args,reason){
    const task=spawnSync(process.execPath,['authoring/build.mjs',...args],
        {cwd:root,encoding:'utf8',windowsHide:true,timeout:120000})
    if(task.error)throw task.error
    const log=task.stdout+task.stderr
    if(reason){
        assert.notEqual(task.status,0,'Expected rejection')
        assert.match(log,reason)
    }else{
        assert.equal(task.status,0,log.slice(-3500))
        process.stdout.write(log)
    }
    return log
}
function sources(folder){
    return fs.readdirSync(folder,{withFileTypes:true}).flatMap(item=>{
        const file=path.join(folder,item.name)
        if(item.name==='node_modules')return []
        if(item.isDirectory())return sources(file)
        return /\.[cm]?ts$/.test(item.name)?[file]:[]
    })
}

// Every SDK file outside the root configuration goes through the renderer
// compiler below. New library files automatically join the same check.
assert.deepEqual(settings.include,['./**/*.ts','./**/*.cts','./**/*.mts'])
const groups=settings.exclude.filter(entry=>entry!=='node_modules')
const files=sources(sdk)
const reflected=groups.flatMap(group=>{
    const start=path.resolve(sdk,group)
    const members=files.filter(file=>file===start||file.startsWith(start+path.sep))
    assert(members.length,'Unused TypeScript group: '+group)
    return members
})
assert.equal(new Set(reflected).size,reflected.length)
run(['--types-only'])
const renderer=['--renderer','--shaders','tests/authoring/sdk.json']
const proof=run([...renderer,'--types-only',...reflected])
assert.match(proof,new RegExp('Checked '+reflected.length+' renderer'))
run([...renderer,...reflected],/Multiple entries require --types-only/)
// Make the second entry fail against a real but insufficient reflection.
run(['--renderer','--shaders','shaders/standard/shaders.json','--types-only',
    'authoring/renderer.ts','authoring/indirect.ts'],/TS2305.*issueElements/)
const graph=path.join(launch,'signal-graph.ts')
const fixtures=[],worlds=[]
for(const file of sources(path.join(root,'tests'))){
    if(file===graph)continue
    const code=fs.readFileSync(file,'utf8')
    if(path.dirname(file)===launch||/from\s*['"]studio(?:\/launcher)?['"]/.test(code))fixtures.push(file)
    if(/from\s*['"][^'"]*\/authoring\/runtime\.js['"]/.test(code))worlds.push(file)
}
run(['--types-only',...fixtures])
run(['--runtime','--types-only',...worlds])
run(['--renderer','--shaders','tests/gpu/renderer/shaders.json','--types-only',graph])
console.log('SDK sources',files.length,'application',files.length-reflected.length,
    'reflected',reflected.length,'application fixtures',fixtures.length,'runtime fixtures',worlds.length)
