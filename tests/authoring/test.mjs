import {spawnSync} from 'node:child_process'
import fs from 'node:fs'
import path from 'node:path'
import {fileURLToPath} from 'node:url'
import assert from 'node:assert/strict'

const engine=path.resolve(path.dirname(fileURLToPath(import.meta.url)),'../..')
const home=path.join(path.resolve(process.env.FRAME_WORK||path.join(engine,'..','engine-work')),'authoring')
fs.mkdirSync(home,{recursive:true})
const stage=fs.mkdtempSync(path.join(home,'test-'))
function run(args,reject){
    const child=spawnSync(process.execPath,['authoring/build.mjs',...args],
        {cwd:engine,windowsHide:true,encoding:'utf8'})
    if(child.error)throw child.error
    const output=child.stdout+child.stderr
    if(reject){
        assert.notEqual(child.status,0,'expected rejection')
        assert.match(output,reject)
        console.log('rejected',args[0],String(reject))
    }else{
        assert.equal(child.status,0,output)
        process.stdout.write(output)
    }
}
try {
    run(['--check'])
    run(['tests/authoring/static.ts','tests/authoring/shading.ts','tests/authoring/filters.ts','tests/authoring/cast.ts',
        'tests/authoring/lights.ts','tests/authoring/surface-fit.ts','tests/authoring/small-contact.ts',
        'tests/launcher/project.ts','tests/launcher/command.ts','tests/launcher/scene-assets.ts','--types-only'])
    const out=path.join(stage,'accept.ir.json')
    // Both public names must also resolve in a normal in-tree build. This
    // entry compares the object behind 'studio' with a direct SDK import.
    run(['tests/launcher/inside-none.ts','--out',out])
    run(['authoring/examples/locomotion-library.ts','--check'])
    run(['tests/authoring/direction.ts','--out',out])
    run(['--verify',out])
    assert.equal(JSON.parse(fs.readFileSync(out,'utf8')).cast.direction.reaches[0].target.space,'palm')
    run(['tests/authoring/shutter.ts','--out',out])
    run(['--verify',out])
    run(['tests/authoring/drives.ts','--out',out])
    run(['--verify',out])
    run(['tests/authoring/runtime.ts','--out',out])
    run(['--verify',out])
    const good=fs.readFileSync(out)
    run(['tests/authoring/bad-resource.ts','--out',out],/TS2345/)
    assert.deepEqual(fs.readFileSync(out),good)
    run(['tests/authoring/bad-value.ts','--out',out],/camera.fov/)
    assert.deepEqual(fs.readFileSync(out),good)
    const bad=path.join(stage,'invalid.ir.json')
    fs.writeFileSync(bad,JSON.stringify({...JSON.parse(good.toString()),skeleton:{asset:'../bad.glb'}}))
    run(['--verify',bad],/invalid asset path/)
    console.log('authoring checks passed, previous IR preserved after rejection')
} finally {
    if(path.dirname(stage)===home&&path.basename(stage).startsWith('test-'))
        fs.rmSync(stage,{recursive:true,force:true})
}
