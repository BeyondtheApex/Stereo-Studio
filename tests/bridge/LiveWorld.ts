import {runtime} from '../../authoring/runtime.js'
import {tiles} from './LiveSchema.js'
const entries=Array.from({length:tiles.capacity},(_,i)=>{
    const row=new Float32Array([i%64,Math.floor(i/64),i%16/16,i%32/32])
    return {owner:i,words:[...new Uint32Array(row.buffer)]}
})
export default runtime({fixedHz:120,
    entities:entries.map(e=>({name:'tile'+e.owner,space:'panel'})),
    modules:['events'],events:['local.a','local.fire'],
    columns:[tiles.column(entries)]})
