/** Optional CPU solver bindings for runtime(). No module path or provider is
 * encoded in the document. The embedding host supplies those capabilities. */
import type {RuntimeColumn} from './runtime.js'

export interface ControlTarget {
    /** One row per entity in the supplied RuntimeIR. */
    owner:number
    tick:number
    position:readonly [number,number,number]
    grip?:boolean
}

function column(name:string,layout:string,stride:number,capacity:number):RuntimeColumn {
    return {name,layout,stride,capacity,owners:[],words:[]}
}

/** The two single-owner columns contain the last accepted command and sample. */
export function solverColumns(command:string,observed:string):RuntimeColumn[] {
    if(command===observed)throw Error('Solver columns overlap')
    return [column(command,'target.v1',24,1),column(observed,'motion.v1',64,1)]
}

/** A cold, typed target column. Rows can be sampled by any host policy. */
export function solverTargets(name:string,targets:readonly ControlTarget[]):RuntimeColumn {
    if(!targets.length||targets.length>65536)throw Error('Invalid solver target count')
    const c=column(name,'target.v1',24,targets.length)
    const view=new DataView(new ArrayBuffer(4))
    const owners=new Set<number>()
    for(const {owner,tick,position,grip=false} of targets){
        if(!Number.isInteger(owner)||owner<0||owner>=65536||owners.has(owner)||
           !Number.isSafeInteger(tick)||tick<=0||typeof grip!=='boolean'||position.length!==3)
            throw Error('Invalid solver target identity')
        owners.add(owner)
        c.owners.push(owner)
        c.words.push(tick>>>0,Math.floor(tick/2**32))
        for(const v of position){
            if(!Number.isFinite(v)||!Number.isFinite(Math.fround(v)))throw Error('Invalid solver position')
            view.setFloat32(0,v,true)
            c.words.push(view.getUint32(0,true))
        }
        c.words.push(Number(grip))
    }
    return c
}
