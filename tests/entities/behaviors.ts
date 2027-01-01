// Exercise a secondary actor and a camera in the existing studio world.
// No application code in this module is needed by the player.
import {behaviors,ensemble,keyframes,restoreProperty,scene,setProperty,skeleton,validate,when,
        type BehaviorAction,type StudioIR} from '../../authoring/sdk.js'
import {studio} from '../../authoring/studio.js'
import {rig} from '../../authoring/companion.js'

if(false){
    // @ts-expect-error Only an actor can be named on a role property.
    setProperty('light.power',2,'guest')
    // @ts-expect-error The value cannot widen the property into a union.
    setProperty('actor.trackEyes',.1)
    // @ts-expect-error Rotation requires xyzw.
    setProperty('actor.leftRotation',[0,0,1])
    // @ts-expect-error Invalid keys are caught before generation.
    restoreProperty('actor.unregistered')
}
const guest='guest'
const actions:BehaviorAction[]=[
    setProperty('actor.yaw',.23),
    setProperty('actor.feet',[-.55,0,-.12],guest),
    setProperty('light.power',1.25),
    setProperty('camera.yaw',.34)
]
const release=when({event:'marker',marker:'clear'},
    restoreProperty('actor.yaw'),restoreProperty('actor.feet',guest),
    restoreProperty('light.power'),restoreProperty('camera.yaw'))
const ir=scene({
    ...studio,history:0,
    cast:ensemble({guest:{skeleton:skeleton(rig,{}),motion:keyframes('actor.feet',[{t:0,value:[.55,0,-.12]}])}}),
    sequence:{markers:[{at:.1,name:'set'},{at:.3,name:'clear'}]},
    behaviors:behaviors(
        when({event:'marker',marker:'set'},...actions),
        when({event:'marker',marker:'set',owner:'timeline',from:.1,until:.3},
            setProperty('camera.yaw',.18)),
        when({event:'marker',marker:'set',until:.1},setProperty('camera.yaw',1.2)),
        release
    )
})
function reject(message:string,change:(copy:StudioIR)=>void){
    const copy=JSON.parse(JSON.stringify(ir)) as StudioIR
    change(copy)
    try{validate(copy)}catch(error){
        if(error instanceof Error&&error.message.includes(message))return
        throw error
    }
    throw new Error('Unexpected admission of '+message)
}
reject('invalid marker',item=>item.behaviors!.rules[0]!.when.marker='absent')
reject('invalid actor',item=>item.behaviors!.rules[0]!.actions[0]=setProperty('actor.yaw',.2,'absent'))
reject('unknown property ID',item=>item.behaviors!.rules[0]!.actions[0]={op:'restore',target:{property:4000000000}})
reject('empty event interval',item=>item.behaviors!.rules[1]!.when.until=.1)
reject('hand filter',item=>item.behaviors!.rules[0]!.when.left=true)
export default ir
