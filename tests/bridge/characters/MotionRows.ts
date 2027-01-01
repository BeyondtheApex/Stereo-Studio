import {records} from '../../../authoring/bridge.js'
import {characterMotion} from '../../../authoring/character-motion.js'
import {float} from '../../../authoring/standard/records.js'
import {layout} from './Studio.js'

function rows(key:keyof typeof characterMotion){
    const shape=characterMotion[key]
    return records({name:key,...shape,capacity:layout.bytes[key]/shape.stride})
}
const joints=rows('jointWorld'),shapes=rows('shapeWeights')
export const controls=[joints,shapes]
export const count=Math.max(...controls.map(c=>c.capacity))
export const columns=[
    joints.column(Array.from({length:joints.capacity},(_,owner)=>({
        owner,words:[owner<joints.capacity/2?.875:.75,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1].map(float)
    }))),
    shapes.column(Array.from({length:shapes.capacity},(_,owner)=>({
        owner,words:[float(owner+4>=shapes.capacity?.5:owner===0?.75:0)]
    })))
]
