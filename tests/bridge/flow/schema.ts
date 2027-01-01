import {records} from '../../../authoring/bridge.js'
import {runtime} from '../../../authoring/runtime.js'

export const tiles=(capacity:number)=>records({name:'tiles',layout:'sensor-v1',stride:16,capacity})
export function world(capacity:number){
    const cols=capacity<=67?8:65
    const entries=Array.from({length:capacity},(_,i)=>({owner:i,words:[i%cols,Math.floor(i/cols),i+1,0]}))
    return runtime({fixedHz:120,entities:entries.map(e=>({space:'grid',name:'tile'+e.owner})),
        columns:[tiles(capacity).column(entries)]})
}
