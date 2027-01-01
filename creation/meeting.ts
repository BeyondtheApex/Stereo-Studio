import {axisAngle,ensemble,keyframes,parallel,scene,schedule,dolly} from '../authoring/sdk.js'
import {compose} from '../authoring/motionlib/retarget.js'
import {rig} from '../authoring/rig.js'
import {rig as partner} from '../authoring/companion.js'
import {choreography,still,walk,turn} from '../authoring/motionlib/index.js'
import {face,expression,smile,blink} from '../authoring/motionlib/expressions.js'
import {film} from './late-train.js'
import {station} from './sets/platform.js'
import {print} from './afterlight.js'

// An arrival at the end of the day. Each performer has an independent stride,
// turn and facial score. Both palm targets and the shared camera are world-space.
const halfTurn=Math.PI/2
const first=choreography(rig,[still(.32),walk(.92,{stepTime:.43}),still(3.04),
    turn(halfTurn,{stepTime:.375}),walk(1.12,{stepTime:.43}),still(.53)])
const second=choreography(partner,[still(.55),walk(.54,{stepTime:.456,first:'right'}),still(3.31),
    turn(-halfTurn,{stepTime:.39}),walk(.97,{stepTime:.42,first:'right'}),still(.37)])
const duration=Math.max(first.duration,second.duration)
// A small inward tilt brings fingertips into the contact patch. Compose
// in palm-local space so each participant keeps the same wrist axis.
const salute=(yaw:number)=>compose(axisAngle([0,1,0],yaw),axisAngle([1,0,0],.10))
const greet=3.16
const weight=[
    {t:0,value:0},{t:2.08,value:0},{t:2.63,value:.92},{t:2.88,value:1},
    {t:3.54,value:1},{t:4.18,value:.24},{t:4.58,value:0}
]
const swing=[
    {t:0,value:0},{t:2.24,value:0},{t:2.89,value:1},{t:3.51,value:1},{t:4.16,value:0}
]
// Blend the elbow only while the upper arm has cleared the ambiguous
// downward pole. Wrist and shoulder still begin to move together.
const elbowSwing=[
    {t:0,value:0},{t:2.49,value:0},{t:2.89,value:1},{t:3.51,value:1},{t:3.89,value:0}
]
export const arrivals={
    traveller:{
        duration:second.duration,
        skeleton:{...second.skeleton,expressions:face(partner,[
            ...blink(.48),smile(1.36,.55,1.37),...blink(2.15,.14),
            expression(2.62,{browRaiseLeft:.57,browRaiseRight:.38},.18,.35,.36),
            smile(3.35,.7,.97),...blink(4.69),...blink(6.84,.21)
        ])},
        motion:parallel(
            keyframes('actor.height',[{t:0,value:1.82}]),
            keyframes('actor.feet',[{t:0,value:[-.977,0,-.018]}]),
            keyframes('actor.yaw',[{t:0,value:halfTurn}]),
            keyframes('actor.rightHand',[
                {t:2.08,value:[-.42,.99,.27]},{t:2.61,value:[-.24,1.33,.275]},
                {t:2.87,value:[-.15,1.46,.255]},{t:greet,value:[-.034775,1.505,.204]},
                {t:3.38,value:[-.073,1.45,.223]},{t:3.76,value:[-.26,1.29,.26]},
                {t:4.34,value:[-.43,.96,.255]}
            ]),
            keyframes('actor.rightWeight',weight),
            keyframes('actor.rightElbow',[{t:0,value:[-.36,1.07,.216]}]),
            keyframes('actor.rightElbowWeight',elbowSwing),
            keyframes('actor.rightRotation',[{t:0,value:salute(halfTurn)}]),
            keyframes('actor.rightRotationWeight',swing),
            keyframes('actor.rightGrip',[{t:0,value:.11},{t:2.8,value:.018},{t:3.58,value:.08},{t:4.23,value:.16}])
        )
    }
}
export const glances=[
    {from:'traveller',to:'$lead',start:0,end:2.45,fadeIn:.54,fadeOut:.26},
    {from:'$lead',to:'traveller',start:.31,end:2.49,fadeIn:.63,fadeOut:.35},
    {from:'traveller',to:'$lead',point:'leftHand',start:2.45,end:3.65,fadeIn:.29,fadeOut:.26,weight:.88},
    {from:'$lead',to:'traveller',point:'rightHand',start:2.49,end:3.56,fadeIn:.22,fadeOut:.28,weight:.78},
    {from:'$lead',to:'traveller',start:3.56,end:5.73,fadeIn:.3,fadeOut:.67},
    {from:'traveller',to:'$lead',start:3.65,end:5.93,fadeIn:.39,fadeOut:.75}
] as const
const cast=ensemble(arrivals,glances)
export const greeting={
    ...film,world:station({continuousFloor:true}),duration,cast,samples:4 as const,
    shading:{...print,params:print.params.map(p=>({...p,keys:[p.keys[0]!]}))},
    sequence:schedule({markers:[{at:1.88,name:'arrival'},{at:greet,name:'touch'},{at:5.3,name:'together'}]}),
    skeleton:{...first.skeleton,expressions:face(rig,[
        ...blink(.31,.15),smile(1.04,.76,1.39),...blink(1.91,.164),
        expression(2.4,{browRaiseLeft:.44,browRaiseRight:.22},.18,.33,.24),
        ...blink(3.24,.17),smile(3.33,.85,1.47),...blink(5.27),smile(5.72,.36,1.3),...blink(7.67,.21)
    ])},
    motion:parallel(
        keyframes('actor.feet',[{t:0,value:[1.325,0,0]}]),
        keyframes('actor.yaw',[{t:0,value:-halfTurn}]),
        keyframes('actor.rightWeight',[{t:0,value:0}]),
        keyframes('actor.leftWeight',weight),
        keyframes('actor.leftHand',[
            {t:2.08,value:[.39,.93,.235]},{t:2.61,value:[.229,1.249,.263]},
            {t:2.9,value:[.149,1.37,.236]},{t:greet,value:[.032775,1.505,.212]},
            {t:3.41,value:[.068,1.44,.223]},{t:3.82,value:[.226,1.22,.27]},
            {t:4.38,value:[.43,.92,.249]}
        ]),
        keyframes('actor.leftElbow',[{t:0,value:[.34,1.04,.211]}]),
        keyframes('actor.leftElbowWeight',elbowSwing),
        keyframes('actor.leftRotation',[{t:0,value:salute(-halfTurn)}]),
        keyframes('actor.leftRotationWeight',swing),
        keyframes('actor.leftGrip',[{t:0,value:.085},{t:2.83,value:.02},{t:3.57,value:.067},{t:4.22,value:.14}]),
        keyframes('light.direction',[{t:0,value:[.47,.63,.81]}]),
        keyframes('light.color',[{t:0,value:[1,.827,.676]}]),
        keyframes('light.power',[{t:0,value:2.31}]),
        keyframes('style.glow',[{t:0,value:.115}]),
        keyframes('style.exposure',[{t:0,value:-.19}]),
        keyframes('style.grain',[{t:0,value:.006}]),
        dolly([
            {t:0,at:[.124,.92,0],yaw:-.18,pitch:.066,distance:3.52,fov:36},
            {t:1.92,at:[-.015,1.135,.095],yaw:-.077,pitch:.081,distance:2.89,fov:34},
            {t:3.11,at:[-.01,1.41,.057],yaw:.12,pitch:.016,distance:2.13,fov:30},
            {t:4.36,at:[-.016,1.376,.05],yaw:.226,pitch:.009,distance:2.22,fov:30},
            {t:5.61,at:[.01,.948,.07],yaw:.097,pitch:.042,distance:3.49,fov:35},
            {t:duration,at:[.026,.965,1.054],yaw:-.22,pitch:.077,distance:3.53,fov:36}
        ])
    )
}
export default scene(greeting)
