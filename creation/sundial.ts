import {ensemble,keyframes,overrideTracks,parallel,scene,schedule,dolly} from '../authoring/sdk.js'
import {oppose} from '../authoring/direction.js'
import {greeting,arrivals} from './meeting.js'

// The two walkers slow down, catch the last light on their fingertips and
// let it go. Only the traveller knows the short arc traced during contact.
const touch=3.15,release=3.749,crest=3.54
const weight=[
    {t:0,value:0},{t:2.08,value:0},{t:2.63,value:.92},{t:2.88,value:1},
    {t:3.91,value:1},{t:4.37,value:.24},{t:4.58,value:0}
]
const turn=[
    {t:0,value:0},{t:2.24,value:0},{t:2.89,value:1},{t:3.88,value:1},{t:4.37,value:0}
]
const guide=[
    {t:0,value:0},{t:2.49,value:0},{t:2.89,value:1},{t:3.87,value:1},{t:4.1,value:0}
]
function reach(side:'left'|'right'){
    return parallel(
        keyframes(`actor.${side}Weight`,weight),
        keyframes(`actor.${side}RotationWeight`,turn),
        keyframes(`actor.${side}ElbowWeight`,guide),
        keyframes(`actor.${side}Grip`,[
            {t:0,value:side==='left'?.085:.11},{t:2.77,value:.044},
            {t:3.98,value:.044},{t:4.23,value:side==='left'?.14:.16}
        ])
    )
}
const traveller={...arrivals.traveller,
    motion:overrideTracks(arrivals.traveller.motion,
        reach('right'),
        keyframes('actor.feet',[{t:0,value:[-.922,0,-.018]}]),
        keyframes('actor.rightElbow',[{t:0,value:[-.322,1.07,.216]}]),
        keyframes('actor.rightHand',[
            {t:2.08,value:[-.42,.99,.27]},{t:2.61,value:[-.24,1.33,.275]},
            {t:2.87,value:[-.15,1.46,.255]},{t:3.13,value:[-.034775,1.522,.204]},
            {t:crest,value:[-.023,1.609,.166]},{t:3.78,value:[-.038,1.568,.194]},
            {t:4.09,value:[-.26,1.29,.26]},{t:4.34,value:[-.43,.96,.255]}
        ])
    )
}
const hands={actor:'traveller',point:'rightHand'} as const
const face={actor:'$lead',point:'eyes'} as const
const other={actor:'traveller',point:'eyes'} as const
const inward=.1
// Both rigs tilt in to touch with the pads of the fingers. The small
// horizontal stagger and vertical shift are in the moving palm's axes.
const together=oppose('traveller','right',.06805,{stagger:[-.008,.00675],tilt:2*inward})
// The gaze shifts between the partner's face and moving fingertips, with
// slightly different anticipation and reaction times for each performer.
const cast=ensemble({traveller},[
    {from:'traveller',to:'$lead',start:0,end:2.42,fadeIn:.54},
    {from:'$lead',to:'traveller',start:.31,end:2.53,fadeIn:.63},
    {from:'traveller',to:'$lead',point:'leftHand',space:'palm',offset:[0,.074,0],
        start:2.42,end:3.57,transition:.36},
    {from:'$lead',to:'traveller',point:'rightHand',space:'palm',offset:[0,.079,0],
        start:2.53,end:3.71,transition:.34},
    {from:'traveller',to:'$lead',start:3.57,end:5.93,transition:.29,fadeOut:.75},
    {from:'$lead',to:'traveller',start:3.71,end:5.73,transition:.32,fadeOut:.67}
],{
    reaches:[{
        start:2.94,end:4.033,fadeIn:touch-2.94,fadeOut:4.033-release,
        actor:'$lead',hand:'left',...together
    }],
    framing:[
        {start:0,end:2.36,fadeIn:.6,fadeOut:.65,focus:other},
        {start:2.56,end:3.98,fadeIn:.6,fadeOut:.36,
            pivot:{...hands,offset:[0,-.012,0]},second:{actor:'$lead',point:'leftHand',offset:[0,-.012,0]},
            focus:hands,convergence:hands},
        {start:4.06,end:5.6,fadeIn:.43,fadeOut:.56,focus:face},
        {start:5.85,end:greeting.duration,fadeIn:1.95,
            pivot:{...face,offset:[0,-.56,0]},second:{...other,offset:[0,-.56,0]},
            focus:face,convergence:other}
    ]
})
export default scene({...greeting,cast,
    sequence:schedule({markers:[
        {at:1.88,name:'recognition'},{at:touch,name:'join'},
        {at:crest,name:'sun'},{at:release,name:'release'},{at:5.3,name:'leave'}
    ]}),
    motion:overrideTracks(greeting.motion,
        reach('left'),
        keyframes('actor.feet',[{t:0,value:[1.255,0,0]}]),
        keyframes('actor.leftElbow',[{t:0,value:[.27,1.04,.211]}]),
        keyframes('actor.leftHand',[
            {t:2.08,value:[.39,.93,.235]},{t:2.61,value:[.229,1.249,.263]},
            {t:2.9,value:[.149,1.37,.236]},{t:3.14,value:[.063,1.516,.218]},
            {t:3.64,value:[.118,1.535,.231]},{t:4.05,value:[.226,1.22,.27]},
            {t:4.38,value:[.43,.92,.249]}
        ]),
        keyframes('style.blur',[{t:0,value:2.3},{t:2.6,value:5.4},{t:crest,value:3.1},
            {t:4.48,value:5.2},{t:6.2,value:1.3}]),
        dolly([
            {t:0,at:[.092,.963,.01],yaw:-.46,pitch:.183,distance:3.54,fov:35},
            {t:1.91,at:[-.035,1.227,.085],yaw:-.072,pitch:.056,distance:2.45,fov:33},
            {t:2.72,at:[-.02,1.435,.178],yaw:.102,pitch:.015,distance:1.845,fov:32},
            {t:crest,at:[.01,1.578,.177],yaw:.183,pitch:.101,distance:1.49,fov:29},
            {t:4.06,at:[.012,1.505,.134],yaw:.214,pitch:.048,distance:1.72,fov:30},
            {t:4.78,at:[.08,1.466,.056],yaw:.307,pitch:.003,distance:1.99,fov:31},
            {t:5.94,at:[.01,1.041,.07],yaw:.143,pitch:.046,distance:3.5,fov:35},
            {t:greeting.duration,at:[0,.96,.98],yaw:-.268,pitch:.094,distance:3.62,fov:36}
        ])
    )
})
