import {library,keyframes,parallel,scene} from '../sdk.js'
import {studio} from '../studio.js'
import {station} from '../../creation/sets/platform.js'
import {rig} from '../rig.js'
import {rig as other} from '../companion.js'
import {source as gestures} from '../motionlib/gestures.js'
import {choreography,walk,still} from '../motionlib/index.js'
import {face,blink,smile} from '../motionlib/expressions.js'

// The imported walk drives the arms and chest. The foot planner is free
// to choose contacts and stride length for this platform and destination.
const score=choreography(rig,[still(.45),walk(1.2,{stepTime:.5}),still(5.45)])
const arrival=score.sections[1]!.end
const actions=library(rig,{other,gestures},{
    sources:{
        other:{translation:'none'},
        gestures:{joints:{'Studio:Head':'Head',Chest:'Spine'}}
    },
    locomotion:score.skeleton.locomotion,
    clips:[
        {source:'other',clip:'walk',start:.32,end:arrival+.18,mask:['RightArm','LeftArm','Spine01'],
            speed:1,offset:.34,fadeIn:.29,fadeOut:.39,weight:.62},
        {source:'gestures',clip:'wave',start:arrival-.18,end:arrival+2.2,loop:false,fadeIn:.24,fadeOut:.41},
        {source:'gestures',clip:2,start:arrival+1.13,end:arrival+2.05,loop:false,mode:'additive'},
        {source:'gestures',clip:'offer',start:arrival+1.9,end:arrival+3.86,loop:false,fadeIn:.30,fadeOut:.32},
        {source:'gestures',clip:'nod',start:arrival+3.64,end:arrival+4.94,loop:false,speed:.75}
    ],
    expressions:face(rig,[...blink(.64),...blink(arrival+.26),smile(arrival+.13,.46,1.93),
        ...blink(arrival+2.82),smile(arrival+3.5,.28,.6)])
})
export default scene({
    ...studio,world:station(),duration:score.duration,skeleton:actions,
    timeline:[{t:0,position:[-.4,1.18,.23] as const,grip:false}],on:[],
    motion:parallel(
        keyframes('actor.rightWeight',[{t:0,value:0}]),
        keyframes('actor.leftWeight',[{t:0,value:0}]),
        keyframes('actor.lookWeight',[{t:0,value:0}]),
        keyframes('actor.feet',[{t:0,value:[-1.35,0,-1.10]}]),
        keyframes('surface.padVisible',[{t:0,value:false}]),
        keyframes('surface.fluidVisible',[{t:0,value:false}]),
        keyframes('camera.pivot',[{t:0,value:[-1.35,.90,-.98]},
            {t:arrival,value:[-1.35,1,.10]},{t:arrival+1.98,value:[-1.38,1.21,.12]}]),
        keyframes('camera.yaw',[{t:0,value:.66},{t:arrival,value:.09},{t:arrival+4.3,value:-.19}]),
        keyframes('camera.pitch',[{t:0,value:.05}]),
        keyframes('camera.distance',[{t:0,value:3.23},{t:arrival,value:3.34},{t:arrival+2.73,value:2.06}]),
        keyframes('camera.convergence',[{t:0,value:3.12},{t:arrival,value:3.2},{t:arrival+2.73,value:2.06}]),
        keyframes('camera.fov',[{t:0,value:37}])
    )
})
