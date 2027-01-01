import {bindings} from '../../../authoring/sdk.js'
import {float} from '../../../authoring/standard/records.js'
import {tint} from './Controls.js'

const unit='actors'
const column={unit,port:tint.name,column:tint.name,layout:tint.layout,stride:tint.stride}
const white=[1,1,1,1].map(float)
const cast={unit,prefix:'cast',duration:1,actors:[
    {skeleton:{asset:'studio.glb',locomotion:{root:[{t:0,yaw:0},{t:1,yaw:.5}]}}},
    {skeleton:{},instanceOf:0,yaw:-.45}
]} as const
const runtime={program:'World.ir.json',columns:[column],edits:[
    ...['left','center','right'].map(owner=>({tick:1,column:'tint',space:'cast',owner,words:white})),
    {tick:4,column:'tint',space:'cast',owner:'right',words:[.2,.1,1,1].map(float)}
]}
const physics={unit,port:'poses',fixedHz:120,duration:1,
    world:{version:1,physics:{hand:{at:[-.4,1.18,.23],radius:.04}},instances:[],forces:[]}} as const

function reject(label:string,fn:()=>void){
    try{fn()}catch(e){
        if(String(e).includes(label))return
        throw e
    }
    throw Error('Missing binding rejection '+label)
}
reject('Empty',()=>bindings({}))
reject('one mesh source',()=>bindings({casts:[{...cast,actors:[cast.actors[1]]}]}))
reject('Duplicate',()=>bindings({runtime,tables:[{unit,port:'tint',stride:16,samples:[{t:0,words:white}]}]}))
reject('table samples',()=>bindings({tables:[{unit,port:'tint',stride:16,samples:[{t:.1,words:white}]}]}))
reject('view order',()=>bindings({headset:[{unit,port:'camera',order:[1,1]}]}))
// @ts-expect-error A float vector cannot be passed as a wide integer stride.
reject('stride',()=>bindings({runtime:{...runtime,columns:[{...column,stride:white}]}}))

export default bindings({casts:[cast],runtime,physics})
