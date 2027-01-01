// Recover the same filter interface from several real, independently optimized
// styles. No test repeats binding numbers from the generated header.
import assert from 'node:assert/strict'
import fs from 'node:fs'
import {scenePorts} from '../../authoring/scene-ports.mjs'

const [base,...styles]=process.argv.slice(2).map(file=>JSON.parse(fs.readFileSync(file,'utf8')).entries)
const filters=styles.flatMap(s=>Object.entries(s).filter(([name])=>name.startsWith('filter_')).map(([,shader])=>shader))
const fields=new Map()
for(const shader of filters)for(const arg of shader.args){
    if(fields.has(arg.name))assert.deepEqual(fields.get(arg.name),arg)
    fields.set(arg.name,arg)
}
const probe={stage:'fragment',entry:'filter_ports',args:[...fields.values()],
    constants:filters.find(s=>s.constants.length).constants}
const emit=(entries,filter=probe)=>scenePorts(entries,filter,new Set(['surfacePixel','develop']))
assert.equal(emit(base),fs.readFileSync(new URL('../../src/bridge/ScenePorts.hpp',import.meta.url),'utf8')
    .replaceAll('\r\n','\n'))

const copy=structuredClone(base)
copy.skinPressure.args[0].binding=Math.max(...copy.skin.args.map(a=>a.binding))+1
assert.throws(()=>emit(copy),/Inconsistent binding/)
assert.throws(()=>emit({...base,filter_alias:base.skin}),/Reserved scene alias/)
assert.throws(()=>emit(base,{...probe,constants:[]}),/Incomplete filter probe/)
assert.throws(()=>emit(base,{...probe,args:[...probe.args,probe.args[0]]}),/Duplicate scene port/)
const bad=structuredClone(probe)
delete bad.args.find(a=>a.access==='sampler').sampler
assert.throws(()=>emit(base,bad),/Invalid sampler/)
console.log('Filter probe matched the independent union. Rejected stale aliases, slots, samplers and missing constants.')
