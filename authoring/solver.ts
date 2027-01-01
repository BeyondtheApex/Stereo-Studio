import {records} from './bridge.js'

export const transformBytes=28
const poseHeaderBytes=112
// Packed rigid transforms are already resident. The count covers only
// additional dynamic bodies, in their authored order, after hand and prop.
export function poses<V>(graph:{externalBuffer(name:string,bytes:number):V},dynamicCount=0){
    if(!Number.isSafeInteger(dynamicCount)||dynamicCount<0||dynamicCount>1048576)
        throw Error('Invalid solver pose count')
    return graph.externalBuffer('poses',poseHeaderBytes+transformBytes*dynamicCount)
}
export const feedback=(capacity=1)=>
    records({name:'solverFeedback',layout:'solver-reactions-v1',stride:32,capacity})

// Both native point streams are tightly packed XYZ + inverse mass. A graph
// declares the active topology. The bridge rejects a mismatched count.
export function surfaceInput<V>(graph:{externalBuffer(name:string,bytes:number):V},
                                channel:'deformable'|'fluid',count:number){
    if((channel!=='deformable'&&channel!=='fluid')||
       !Number.isSafeInteger(count)||count<1||count>0x0fffffff)
        throw Error('Invalid solver surface layout')
    return graph.externalBuffer(channel,count*16)
}
