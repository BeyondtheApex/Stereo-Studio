/** A host chooses the actual module paths, input stream and execution duration. */
import type {RuntimeIR, RuntimeEntitySpec, RuntimeColumn} from './generated/runtime/wire.js'
export type {RuntimeIR, RuntimeEntitySpec, RuntimeColumn}

export interface World {
    fixedHz:number
    entities?:readonly RuntimeEntitySpec[]
    columns?:readonly RuntimeColumn[]
    modules?:readonly string[]
    events?:readonly string[]
}

export function validateRuntime(ir:RuntimeIR):RuntimeIR {
    if(!Number.isInteger(ir.fixedHz)||ir.fixedHz<1||ir.fixedHz>480)throw Error('Invalid fixedHz')
    const label=(x:string)=>{
        if(!/^[a-zA-Z0-9_.-]{1,64}$/.test(x))throw Error('Invalid runtime identifier '+x)
        return x
    }
    const unique=(list:string[],field:string)=>{
        if(new Set(list).size!==list.length)throw Error('Duplicate '+field)
    }
    unique(ir.modules.map(label),'module')
    unique(ir.events.map(label),'event')
    if(ir.entities.some(e=>e.space==='native'))throw Error('Reserved module namespace native')
    unique(ir.entities.map(e=>label(e.space)+'/'+label(e.name)),'entity')
    const columns=ir.columns??[]
    unique(columns.map(c=>label(c.name)),'column')
    let allocated=0
    for(const c of columns){
        label(c.layout)
        if(!Number.isInteger(c.stride)||c.stride<4||c.stride>16384||c.stride%4||
            !Number.isInteger(c.capacity)||c.capacity<1||c.capacity>1048576||
            c.owners.length>c.capacity||c.words.length*4!==c.owners.length*c.stride||
            new Set(c.owners).size!==c.owners.length||
            c.owners.some(i=>!Number.isInteger(i)||i<0||i>=ir.entities.length)||
            c.words.some(v=>v!==(v>>>0)))throw Error('Invalid column '+c.name)
        allocated+=c.capacity*c.stride
    }
    if(allocated>2**30)throw Error('Runtime column storage exceeds 1 GiB')
    return ir
}
export function runtime({fixedHz,entities=[],columns,modules=[],events=[]}:World):RuntimeIR {
    return validateRuntime({format:'studio-runtime',version:1,fixedHz,
        entities:entities.map(e=>({...e})),modules:[...modules],events:[...events],
        ...(columns?{columns:columns.map(c=>({...c,owners:[...c.owners],words:[...c.words]}))}:{})})
}
