#!/usr/bin/env node
// Fast offline check. A clean CI run should also regenerate with build.mjs --check.
import fs from 'node:fs'
import {portableVerifier} from './gpu.mjs'
import path from 'node:path'
import {fileURLToPath} from 'node:url'
import {createHash} from 'node:crypto'

const folder=path.dirname(fileURLToPath(import.meta.url))
const root=path.dirname(folder)
export function checkGenerated() {
    const manifest=JSON.parse(fs.readFileSync(path.join(folder,'generated/manifest.json'),'utf8'))
    const stale=[]
    const inputs=fs.readdirSync(folder).filter(n=>/\.(tsp|mjs)$|^package(-lock)?\.json$/.test(n))
    for(const name of inputs)if(!manifest.inputs['contracts/'+name])stale.push(name)
    for(const [name,expected] of Object.entries({...manifest.inputs,...manifest.outputs})) {
        const full=path.join(root,name)
        if(!fs.existsSync(full)||createHash('sha256').update(
            fs.readFileSync(full,'utf8').replaceAll('\r\n','\n')).digest('hex')!==expected)
            stale.push(name)
    }
    const verifier=fs.readFileSync(path.join(root,'tools/bundle.py'),'utf8')
    const gpu=JSON.parse(fs.readFileSync(path.join(folder,'generated/gpu.json'),'utf8'))
    if(portableVerifier(verifier,gpu)!==verifier)stale.push('tools/bundle.py')
    if(stale.length)throw Error('Stale data contract. Run node contracts/build.mjs\n'+stale.join('\n'))
}
if(process.argv[1]&&path.resolve(process.argv[1])===fileURLToPath(import.meta.url)){
    checkGenerated()
    console.log('Generated bindings match the source manifest')
}
