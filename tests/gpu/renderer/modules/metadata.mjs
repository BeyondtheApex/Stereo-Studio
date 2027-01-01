import assert from 'node:assert/strict'
import fs from 'node:fs'
import path from 'node:path'
import {checkPasses,describe} from '../../../../authoring/pass-manifest.mjs'

const root=process.argv[2],doc=path.join(root,'scene.ir.json')
if(process.argv[3]==='--outside'){
    assert.throws(()=>describe(root,'linked/pass.json',1,1),/Manifest escapes package root/)
    process.exit(0)
}
const cases=JSON.parse(fs.readFileSync(path.join(root,'cases.json'),'utf8'))
for(const [file,ok] of Object.entries(cases)){
    const check=()=>describe(root,file,1,1)
    if(ok)assert.equal(check().name,'fixture.counter')
    else assert.throws(check,/Render pass /,file)
}
const manifest='absent/passes/probe/pass.json'
const {name,contract,configVersion,views}=describe(root,manifest,1,1)
const step={name:'Measure',op:'external',extension:{name,manifest,contract,configVersion,views}}
const graph={format:'studio-renderer',steps:[step]}
const program={format:'studio-render-session',pipelines:[
    {name:'Reference',graph},{name:'Preview',graph:structuredClone(graph)}]}
checkPasses(graph,doc)
checkPasses(program,doc)
for(const key of ['name','contract','configVersion','mode','maxBatch','history']){
    const invalid=structuredClone(program),extension=invalid.pipelines[1].graph.steps[0].extension
    if(key in extension)extension[key]='changed'
    else extension.views[key]='changed'
    assert.throws(()=>checkPasses(invalid,doc),/Pipeline Preview, step Measure.*Mismatched/)
}
console.log('PASS offline metadata without DLLs, session contract, all six mismatches')
