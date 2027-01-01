import {scene,keyframes,parallel,world,schedule} from '../../authoring/sdk.js'
import {studio} from '../../authoring/studio.js'
import {day,desk} from '../../creation/sets/loft.js'

// The simulated right hand rests above a sphere. A normal press,
// tracking loss, re-entry with a held trigger and a later press all
// operate on one physical scene, without moving the scene between frames.
const table={top:.85,center:[.25,.6] as const,half:[.65,.38] as const}
const hand=[.25,1.02,.60] as const
export default scene({...studio,
    // Haptic binding and input-corruption checks compare every solver tick.
    // Keep XR predictions live while selecting an explicit synchronous replay.
    runtime:{base:{simulation:'fixed'}},
    world:world({
        objects:{},lights:day,scenery:desk(table),
        physics:{table,hand:{at:hand,radius:.04},
            prop:{at:[.25,.915,.60],radius:.065,color:[.85,.17,.04],finish:'inlaid'}}
    }),
    timeline:[{t:0,position:hand,grip:false}],
    motion:parallel(
        keyframes('actor.feet',[{t:0,value:[.52,-.1,.25]}]),
        keyframes('actor.rightWeight',[{t:0,value:1}])
    ),
    sequence:schedule({
        ownership:[{at:0,until:8,owner:'controller'}],
        pulses:[{on:'grab',hand:'right',amplitude:.18,seconds:.013},
            {on:'release',hand:'right',amplitude:.12,seconds:.01}]
    })
})
