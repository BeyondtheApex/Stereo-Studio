import {bindings} from '../../authoring/sdk.js'

const runtime={program:'SolverWorld.ir.json',columns:[]}
const fluid={unit:'spill',port:'fluid',count:414}
const deformable={unit:'impact',port:'deformable',count:143}
const joint={space:'rig',owner:'wrist',body:'$prop'}
const feedback={unit:'impact',port:'loads',rows:[joint]}
const world={
    version:1,instances:[],forces:[],
    physics:{
        table:{top:.99,center:[0,.47],half:[.68,.32]},
        hand:{at:[-.4,1.18,.23],radius:.04},
        prop:{at:[-.27,1.055,.32],radius:.065,color:[1,1,1]},
        pad:{enabled:true,center:[.21,.36]},
        fluid:{enabled:true,center:[.469,.485]}
    },
    drives:[{id:0,body:'$prop',start:0,end:1,keys:[
        {t:0,position:[-.22,1.08,.32]},
        {t:1,position:[-.2,1.35,.36]}
    ]}]
} as const
const physics={unit:'spill',port:'poses',fixedHz:120,duration:1,world,fluid,deformable,feedback}
function reject(part:string,fn:()=>unknown) {
    try{fn()}catch(error){if(String(error).includes(part))return;throw error}
    throw Error('Accepted '+part)
}
reject('requires a Runtime',()=>bindings({physics}))
reject('Duplicate Renderer input',()=>bindings({runtime,physics:{...physics,fluid:{...fluid,port:'poses'}}}))
reject('Duplicate solver feedback',()=>bindings({runtime,physics:{...physics,feedback:{...feedback,rows:[joint,joint]}}}))
reject('Unknown solver feedback drive',()=>bindings({runtime,physics:{...physics,feedback:{...feedback,rows:[{...joint,body:'absent'}]}}}))
reject('requires active particles',()=>bindings({runtime,physics:{...physics,world:{...world,physics:{hand:world.physics.hand,pad:world.physics.pad}}}}))
reject('Reserved solverFeedback',()=>bindings({runtime:{...runtime,edits:[{space:'rig',owner:'wrist',column:'solverFeedback',tick:1}]},physics}))
// @ts-expect-error Surface counts are integers, never strings.
reject('count',()=>bindings({runtime,physics:{...physics,fluid:{...fluid,count:'414'}}}))
export default bindings({runtime,physics})
