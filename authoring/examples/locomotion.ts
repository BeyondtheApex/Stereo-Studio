import {keyframes,parallel,scene} from '../sdk.js'
import {studio} from '../studio.js'
import {station} from '../../creation/sets/platform.js'
import {rig} from '../rig.js'
import {choreography,walk,turn,sit,stand,still} from '../motionlib/index.js'

// The stage origin may be moved without editing a single step. A seat at
// approximately (-1.67, 0.44, 0.1) corresponds to this actor and placement.
export const actions=[
    still(.35),walk(1.20),turn(Math.PI/2),still(.17),
    sit(1.45,{height:.44}),still(.96),stand(),still(.40)
]
export const score=choreography(rig,actions)
export const performance={
    ...studio,world:station(),duration:score.duration,
    timeline:[{t:0,position:[-.40,1.18,.23] as const,grip:false}],
    on:[],
    motion:parallel(
        keyframes('actor.rightWeight',[{t:0,value:0}]),
        keyframes('actor.leftWeight',[{t:0,value:0}]),
        keyframes('actor.lookWeight',[{t:0,value:0}]),
        keyframes('actor.feet',[{t:0,value:[-1.35,0,-1.10]}]),
        keyframes('surface.padVisible',[{t:0,value:false}]),
        keyframes('surface.fluidVisible',[{t:0,value:false}]),
        keyframes('camera.pivot',[
            {t:0,value:[-1.35,.9,-.98]},{t:2.5,value:[-1.35,.9,.10]},
            {t:4.10,value:[-1.37,.9,.10]},{t:5.6,value:[-1.48,.70,.10]},
            {t:6.50,value:[-1.48,.70,.10]},{t:7.86,value:[-1.35,.9,.10]}
        ]),
        keyframes('camera.yaw',[{t:0,value:.86},{t:4.1,value:.18},{t:8,value:.30}]),
        keyframes('camera.pitch',[{t:0,value:.09}]),
        keyframes('camera.distance',[{t:0,value:3.25}]),
        keyframes('camera.convergence',[{t:0,value:3.25}]),
        keyframes('camera.fov',[{t:0,value:37}])
    )
}
export default scene({...performance,skeleton:score.skeleton})
