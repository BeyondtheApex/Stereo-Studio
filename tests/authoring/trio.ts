import {ensemble,keyframes,parallel,scene,skeleton,dolly} from '../../authoring/sdk.js'
import {rig} from '../../authoring/rig.js'
import {blink,face,smile} from '../../authoring/motionlib/expressions.js'
import {film} from '../../creation/late-train.js'
import {station} from '../../creation/sets/platform.js'

function dancer(x:number){
    return {
        duration:2,
        skeleton:skeleton(rig,{expressions:face(rig,[smile(.1,.85,.6),...blink(.64)])}),
        motion:parallel(
            keyframes('actor.feet',[{t:0,value:[x,0,0]}]),
            keyframes('actor.leftWeight',[{t:0,value:0},{t:1,value:1},{t:2,value:0}]),
            keyframes('actor.leftHand',[{t:0,value:[x+.28,.88,.1]},
                {t:1,value:[x+.36,1.67,.285]},{t:2,value:[x+.3,.92,.16]}])
        )
    }
}
export default scene({
    ...film,world:station({continuousFloor:true}),duration:3,
    skeleton:skeleton(rig,{}),
    cast:ensemble({
        east:{...dancer(.89),time:[{at:0,animation:0},{at:1,animation:1},{at:2,animation:1},{at:3,animation:2}]},
        west:{...dancer(-.89),time:[{at:0,animation:2},{at:2,animation:0},{at:3,animation:1}]}
    }),
    motion:parallel(
        keyframes('actor.rightWeight',[{t:0,value:0}]),
        dolly([{t:0,at:[0,1,.08],yaw:0,pitch:0,distance:3.24,fov:36}])
    )
})
