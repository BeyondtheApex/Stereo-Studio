import {ensemble,keyframes,parallel,scene,skeleton,dolly} from '../../authoring/sdk.js'
import {rig} from '../../authoring/rig.js'
import {face,blink,smile} from '../../authoring/motionlib/expressions.js'
import {film} from '../../creation/late-train.js'
import {station} from '../../creation/sets/platform.js'

const dancers=Object.fromEntries(Array.from({length:7},(_,i)=>{
    const x=(i%4-1.5)*.91,z=i>3?.42:-.44,t=.12*i
    return ['dancer_'+i,{
        skeleton:skeleton(rig,{expressions:face(rig,[...blink(.24+t),smile(.6+t,.67,.36)])}),
        motion:parallel(
            keyframes('actor.feet',[{t:0,value:[x,0,z]}]),
            keyframes('actor.leftHand',[{t:t,value:[x+.28,.91,z+.114]},
                {t:t+.79,value:[x+.34,1.62,z+.295]},{t:t+1.48,value:[x+.39,1.43,z+.266]}]),
            keyframes('actor.leftWeight',[{t:t,value:0},{t:t+.79,value:1},{t:t+2,value:0}])
        )
    }]
}))
export default scene({
    ...film,world:station({continuousFloor:true}),duration:3,
    cast:ensemble(dancers),skeleton:skeleton(rig,{}),
    motion:parallel(
        keyframes('actor.feet',[{t:0,value:[1.365,0,.42]}]),
        keyframes('actor.rightWeight',[{t:0,value:0}]),
        dolly([{t:0,at:[0,1.08,.07],yaw:.092,pitch:.12,distance:4.15,fov:38}])
    )
})
