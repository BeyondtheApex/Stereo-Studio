import type {Renderer,View} from './renderer.js'
import {issueElements} from 'studio/shaders'

type Buffer=View<'buffer'>
type Compute=Parameters<Renderer['dispatch']>[1]
export interface Workload {
    name:string
    count:Buffer
    capacity:number
    vertices?:number
    kernel:(status:Buffer)=>Compute
}

/** The first status word is the number of live elements. The second is
 * nonzero if the source exceeded its capacity. Empty and rejected streams
 * emit no work. Initialize outputs first and guard the kernel's last group.
 * Include shaders/work/shaders.json in the offline program manifest. */
export function elements(g:Renderer,{name,count,capacity,kernel,vertices=0}:Workload){
    if(!Number.isInteger(capacity)||capacity<1||capacity>0xffffffff||count.kind!=='buffer'||count.count!==4||
        !Number.isInteger(vertices)||vertices<0||vertices>0xffffffff)throw Error('Invalid element stream '+name)
    const commands=g.buffer(name+'.commands',32)
    const status=g.buffer(name+'.status',8)
    const entry=kernel(status)
    const width=g.groupWidth(entry)
    g.elements(name+'.issue',g.bind(issueElements,{elements:count,commands,status},{capacity,width,vertices}),1)
    g.dispatch(name,entry,{indirect:g.slice(commands,0,12),limit:[Math.ceil(capacity/width),1,1]})
    return {status,draw:g.slice(commands,16,16)}
}
