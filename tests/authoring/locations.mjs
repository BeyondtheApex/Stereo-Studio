// Real offline invocations with nested imports, deferred validation, failed
// Slang compilation, direct literal exports and input received as raw bytes.
import assert from 'node:assert/strict'
import {spawnSync} from 'node:child_process'
import fs from 'node:fs'
import path from 'node:path'
import {fileURLToPath} from 'node:url'

const engine=fileURLToPath(new URL('../../',import.meta.url))
const home=path.join(process.env.FRAME_WORK??path.resolve(engine,'../engine-work'),'authoring')
fs.mkdirSync(home,{recursive:true})
const temp=fs.mkdtempSync(path.join(home,'declaration sites-'))
const dest=path.join(temp,'kept.ir.json')
const initial=fs.readFileSync(path.join(engine,'authoring/studio.ir.json'))
const entry=file=>'tests/authoring/sites/'+file+'.ts'
function rejected(args,expected){
    const proc=spawnSync(process.execPath,['authoring/build.mjs',...args],
        {cwd:engine,encoding:'utf8',windowsHide:true,timeout:90000})
    if(proc.error)throw proc.error
    const trace=(proc.stdout+proc.stderr).replaceAll('\\','/')
    assert.equal(proc.status,1,trace)
    console.log(trace.trim().split(/\r?\n/)[0].slice(0,280))
    for(const re of expected)assert.match(trace,re)
    assert(!trace.includes('/js/engine/')&&!trace.includes('at node:internal/'),trace)
    assert.deepEqual(fs.readFileSync(dest),initial,'A rejected replacement overwrote the original')
}
try{
    fs.writeFileSync(dest,initial)
    const out=['--out',dest]
    const manifest=path.join(temp,'shaders.json')
    fs.writeFileSync(manifest,'{}')
    const binding=path.join(temp,'existing.ts')
    fs.writeFileSync(binding,'export const prior=true\n')
    rejected(['--renderer',entry('Copy'),'--shaders',manifest,'--emit-bindings',binding,...out],
        [/sites\/Transfer\.ts:6:\d+ /,/transfer uninitialized read of unwritten/,/\[step 0 transfer\]/])
    assert.equal(fs.readFileSync(binding,'utf8'),'export const prior=true\n')
    rejected(['--runtime',entry('Runtime'),...out],[/sites\/Runtime\.ts:3:14 /,/\/columns\/0\/capacity/])
    rejected([entry('Graph'),...out],[/sites\/Graph\.ts:8:\d+ /,/duplicate node rig/,/\[graph node rig\]/])
    rejected([entry('Compute'),...out],[/sites\/Compute\.ts:3:\d+ /,/diagnostic/,/advance\.slang/,/absentEntry/])
    // The project lives outside the SDK. Stack traces must resolve through
    // the temporary drive junction and never expose its generated JS path.
    const external=path.join(temp,'editor.ts')
    fs.writeFileSync(external,fs.readFileSync(path.join(engine,entry('Graph')),'utf8')
        .replace('../../../authoring/sdk.js','studio'))
    rejected(['--project-root',temp,external,...out],[/editor\.ts:8:\d+ /,/duplicate node rig/])
    const original=initial.toString('utf8')
    const raw=path.join(temp,'probe.ir.json')
    fs.writeFileSync(raw,original.replace('"version": 1','"version": 1, "vers\\u0069on": 1'))
    rejected(['--verify',raw],[/probe\.ir\.json Duplicate property version/])
    const sample=JSON.parse(original)
    sample.shading={version:1,params:[],programs:{surface:[]}}
    fs.writeFileSync(raw,JSON.stringify(sample))
    rejected(['--verify',raw],[/probe\.ir\.json /,/Invalid shader programs|scene\/shading/])
    console.log('Verified source locations, publication boundaries and preservation of the previous program')
}finally{
    fs.rmSync(temp,{recursive:true,force:true})
}
