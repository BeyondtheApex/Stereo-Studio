import {checkRendererBindings} from './generated/checks.cjs'
import type {RendererBindings} from './generated/wire.js'
import {checkRecord,type Input} from './record.js'
import {characterMotion} from './character-motion.js'

/** Host-side inputs are a separate file. A renderer graph never imports
 * this module or needs to know which application produces its resources. */
export function bindings(spec:Input<Omit<RendererBindings,'format'|'version'>>):RendererBindings {
    const doc:unknown={...spec,format:'studio-renderer-bindings',version:1}
    checkRecord(checkRendererBindings,doc,'bindings')
    const seen=new Set<string>()
    function claim(unit:string,port:string){
        if(![unit,port].every(n=>/^[a-zA-Z0-9_.-]{1,96}$/.test(n)))throw Error('Invalid Renderer port')
        const key=unit+'/'+port
        if(seen.has(key))throw Error('Duplicate Renderer input '+key)
        seen.add(key)
    }
    for(const {unit,port,stride,samples} of doc.tables??[]){
        claim(unit,port)
        if(stride%4||samples[0]!.t!==0||samples.some((s,i)=>s.words.length!==samples[0]!.words.length||
           s.words.length*4%stride!==0||i>0&&s.t<=samples[i-1]!.t))throw Error('Invalid table samples '+port)
    }
    for(const {unit,port,samples} of doc.images??[]){
        claim(unit,port)
        if(samples[0]!.t!==0||samples.some((s,i)=>i>0&&s.t<=samples[i-1]!.t))
            throw Error('Invalid texture samples '+port)
    }
    for(const {unit,port,stride,countPort} of doc.runtime?.columns??[]){
        claim(unit,port)
        if(countPort!==undefined)claim(unit,countPort)
        if(stride%4)throw Error('Invalid column stride '+port)
    }
    for(const {unit,prefix,actors} of doc.casts??[]){
        for(const key of ['world','rest','indices','batches','shapeRows','shapeDeltas','correctedSkin'])
            claim(unit,prefix+'.'+key)
        for(const [key,{layout,stride}] of Object.entries(characterMotion)){
            const port=prefix+'.'+key
            const match=(r:{unit:string,port:string})=>r.unit===unit&&r.port===port
            const table=doc.tables?.find(match),column=doc.runtime?.columns.find(match)
            if(!column&&!table)claim(unit,port)
            if(table&&table.stride!==stride||
               column&&(column.layout!==layout||column.stride!==stride||column.countPort!==undefined))
                throw Error('Incompatible character provider '+port)
        }
        for(const [i,a] of actors.entries()){
            if(a.instanceOf===undefined?!a.skeleton.asset:a.skeleton.asset!==undefined||a.instanceOf>=i)
                throw Error('Expected one mesh source for '+prefix+' actor '+i)
        }
    }
    for(const {unit,port,order} of doc.headset??[]){
        claim(unit,port)
        if(new Set(order).size!==order.length||order.some(i=>i>=2))throw Error('Invalid headset view order')
    }
    if(doc.runtime&&!doc.runtime.columns.length&&!doc.physics?.feedback)
        throw Error('Runtime requires a column or solver feedback')
    if(doc.physics){
        const {unit,port,world,deformable,fluid,feedback}=doc.physics
        claim(unit,port)
        if(deformable){
            claim(deformable.unit,deformable.port)
            if(!world.physics.pad?.enabled)throw Error('Deformable source requires an active surface')
        }
        if(fluid){
            claim(fluid.unit,fluid.port)
            if(!world.physics.fluid?.enabled)throw Error('Fluid source requires active particles')
        }
        if(feedback){
            claim(feedback.unit,feedback.port)
            if(!doc.runtime)throw Error('Solver feedback requires a Runtime')
            if(doc.runtime.columns.some(c=>c.column==='solverFeedback')||
               doc.runtime.edits?.some(e=>e.column==='solverFeedback'))
                throw Error('Reserved solverFeedback column')
            const owners=new Set<string>(),bodies=new Set<string>()
            for(const {space,owner,body} of feedback.rows){
                const key=JSON.stringify([space,owner])
                if(owners.has(key)||bodies.has(body))throw Error('Duplicate solver feedback owner or drive')
                if(body==='$hand'?!world.physics.hand:!world.drives?.some(d=>d.body===body))
                    throw Error('Unknown solver feedback drive '+body)
                owners.add(key);bodies.add(body)
            }
        }
    }
    if(!seen.size)throw Error('Empty Renderer bindings')
    return doc
}
