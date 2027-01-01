// Reflect the final ray variables and literal SBT operands. Slang's binding
// JSON omits hit attributes and may optimize unused payload declarations.
const stages=new Set(['raygeneration','closesthit','miss','anyhit','intersection','callable'])
const classes=new Map([[5338,'payload'],[5342,'payload'],[5328,'callable'],[5329,'callable'],[5339,'attribute']])
import {recordLayout} from './record-layout.mjs'
function require(ok,label){if(!ok)throw Error(label)}
export function rayInspection(stage,entry){
    if(!stages.has(stage))return
    const layout=recordLayout(entry),{constants}=layout
    const records=[],rays=[],calls=[]
    const fixed=id=>{
        require(constants.has(id),entry+' SBT indices must be compile-time constants')
        return constants.get(id)
    }
    function visit(op,n,word){
        layout.visit(op,n,word)
        if(op===59&&classes.has(word(3))){ // OpVariable
            records.push({kind:classes.get(word(3)),...layout.variable(word)})
        }
        if(op===4445){ // OpTraceRayKHR
            const offset=fixed(word(4))
            require(n===12&&offset<16&&fixed(word(5))<16,entry+' invalid SBT operands')
            rays.push({offset,miss:fixed(word(6))})
        }
        if(op===4446){ // OpExecuteCallableKHR
            require(n===3&&stage!=='callable',entry+' nested callable')
            calls.push(fixed(word(1)))
        }
    }
    return {visit,interface:{records,rays,calls}}
}
export function hitShaders(hit){
    return [hit.closest,...(hit.any?[hit.any]:[]),...(hit.intersection?[hit.intersection]:[])]
}
export function checkTrace(trace,steps,modules){
    const offsets=new Set(),inputs=new Set(),shapes=new Map()
    function inspect(shader){
        const {records,rays,calls}=modules.get(shader.module).ray
        for(const r of records){
            require(!shapes.has(r.kind)||shapes.get(r.kind)===r.signature,shader.entry+' incompatible '+r.kind)
            shapes.set(r.kind,r.signature)
            const limit=trace.budget?.[r.kind+'Bytes']
            require(!limit||r.bytes<=limit,shader.entry+' exceeded '+r.kind+' budget')
        }
        for(const {offset,miss} of rays){
            require(miss<trace.misses.length&&offset<trace.hits.length,shader.entry+' group index outside SBT')
            require(shader.stage==='raygeneration'||trace.recursion>=2,shader.entry+' nested TraceRay requires recursion')
            offsets.add(offset)
        }
        for(const index of calls)require(index<trace.callables.length,shader.entry+' invalid callable index')
        for(const a of shader.args)if(a.acceleration!==undefined)inputs.add(a.acceleration)
    }
    inspect(trace.generation)
    trace.misses.forEach(inspect)
    for(const hit of trace.hits){
        shapes.delete('attribute')
        hitShaders(hit).forEach(inspect)
    }
    trace.callables.forEach(inspect)
    const match=(record,bounds)=>[...offsets].every(offset=>{
        const hit=trace.hits[record+offset]
        return !!hit&&!!hit.intersection===bounds
    })
    require(trace.hits.some((_,i)=>match(i,true)||match(i,false)),trace.name+' invalid hit offsets')
    for(const id of inputs){
        const source=steps[id]
        if(source.op==='build')for(const instance of source.instances)
            require(match(instance.record??0,source.meshes[instance.mesh].kind==='aabbs'),
                    trace.name+' incompatible instance hit record')
    }
}
