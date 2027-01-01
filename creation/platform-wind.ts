import {scene,keyframes,parallel,skeleton,dolly,schedule} from '../authoring/sdk.js'
import {rig} from '../authoring/companion.js'
import {blink,face,glance,expression,hand} from '../authoring/motionlib/expressions.js'
import {film} from './late-train.js'

// A small draft and then a strong gust. The authored score has no step or
// pelvis keys. Support and foot corrections result from the external load.
export default scene({
    ...film,duration:5.6,
    sequence:schedule({
        time:[{at:0,animation:0},{at:2.12,animation:2.12},{at:2.4,animation:2.22},{at:5.60,animation:5.60}],
        markers:[{at:.85,name:'breeze'},{at:2.12,name:'gust'},{at:4.35,name:'calm'}],
        support:{
            mass:75,allowStep:true,recoveryHz:1.06,dampingRatio:.78,
            loads:[
                {at:.85,point:[0,1.37,.05],impulse:[-8,0,0]},
                {at:2.12,point:[0,1.34,.04],impulse:[60,0,-1.5]},
                {at:2.17,duration:.24,point:[0,1.28,.08],force:[27,0,0]}
            ]
        }
    }),
    skeleton:skeleton(rig,{
        expressions:face(rig,[
            ...blink(.82,.169),glance(1.2,-.56,.03,.82),
            ...blink(2.13,.26),expression(2.17,{browPinch:.6,browRaiseRight:.26},.17,.22,.44),
            glance(2.51,.52,-.32,.74),...blink(3.76,.17)
        ]),
        fingers:[...hand('left',[{t:0,pose:'relaxed'},{t:2.12,pose:'relaxed'},{t:2.38,pose:'open'},{t:3.46,pose:'relaxed'}])]
    }),
    motion:parallel(
        keyframes('actor.rightWeight',[{t:0,value:0},{t:2.1,value:0},{t:2.41,value:.68},{t:3.31,value:0}]),
        keyframes('actor.rightHand',[{t:0,value:[-.42,.91,.16]},{t:2.26,value:[-.6,1.17,.29]},{t:3.15,value:[-.39,.93,.16]}]),
        keyframes('actor.leftWeight',[{t:0,value:0},{t:2.12,value:0},{t:2.48,value:.93},{t:3.42,value:0}]),
        keyframes('actor.leftHand',[{t:0,value:[.42,.92,.13]},{t:2.4,value:[.66,1.2,.31]},{t:3.4,value:[.4,.92,.13]}]),
        keyframes('actor.lookAt',[{t:0,value:[.13,1.3,1.4]},{t:1.48,value:[-2,1.4,1]},{t:2.48,value:[.85,.57,.5]},{t:4,value:[.35,1.58,1.8]}]),
        keyframes('actor.lookWeight',[{t:0,value:.42}]),
        keyframes('light.direction',[{t:0,value:[.6,.58,.61]}]),
        keyframes('light.power',[{t:0,value:2.05}]),
        keyframes('style.exposure',[{t:0,value:-.16}]),
        dolly([
            {t:0,at:[.02,.87,.04],yaw:-.21,pitch:.043,distance:3.17,fov:36},
            {t:5.6,at:[.04,.87,.04],yaw:-.24,pitch:.045,distance:3.19,fov:36}
        ])
    )
})
