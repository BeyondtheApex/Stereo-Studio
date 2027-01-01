import {ensemble,graph,keyframes,overrideTracks,validate,dolly,bodyAnchor,handPressure} from '../authoring/sdk.js'
import {palmOrientation} from '../authoring/motionlib/palms.js'
import {armillary} from './styles/armillary.js'
import {contactShadows} from './styles/contact-light.js'
import pressure from './under-pressure.js'
import {set} from './magnet.js'

// A small brass pointer draws the globe out of the right hand. The left
// hand shields it for a moment, then the operator lets the globe settle.
const globe=bodyAnchor(set,'$prop')
const rim=bodyAnchor(set,'$prop',{offset:[0,.008,.052]})
const tip=bodyAnchor(set,'needle',{space:'body',offset:[.064,0,0]})
const base=bodyAnchor(set,'core',{offset:[0,.16,0]})
const eyes={actor:'$lead',point:'eyes'} as const
const cast=ensemble({},[
    {from:'$lead',...globe,start:0,end:2.08,weight:1},
    {from:'$lead',...tip,start:2.08,end:2.72,transition:.26,weight:.78},
    {from:'$lead',...globe,start:2.72,end:5.74,transition:.23,weight:.92,fadeOut:.47}
],{
    reaches:[{actor:'$lead',hand:'left',target:{...globe,offset:[.072,.006,-.158]},
        rotation:palmOrientation([-.04,.96,.25],[-1,.03,.12]),start:3.38,end:5.41,fadeIn:.48,fadeOut:.66}],
    framing:[
        {start:0,end:3.48,fadeIn:1.08,fadeOut:.64,
            pivot:{...globe,offset:[0,.022,.017]},focus:rim,convergence:rim},
        {start:3.48,end:5.68,fadeIn:.49,fadeOut:.61,
            pivot:globe,second:base,mix:.48,focus:rim,convergence:globe},
        {start:5.68,end:pressure.duration,fadeIn:.59,focus:eyes}
    ]
})
const motion=overrideTracks({duration:pressure.duration,tracks:pressure.tracks??[]},
    keyframes('actor.leftWeight',[{t:0,value:0},{t:1.91,value:0},{t:2.93,value:1},{t:6.35,value:1}]),
    keyframes('actor.leftHand',[
        {t:0,value:[.28,.87,.083]},{t:2.17,value:[.314,1.023,.025]},
        {t:2.58,value:[.371,1.227,.052]},{t:2.86,value:[.414,1.262,.174]},{t:3.05,value:[.466,1.289,.239]},
        {t:3.53,value:[.443,1.309,.284]},{t:4.56,value:[.432,1.318,.326]},
        {t:5.36,value:[.462,1.18,.301]},{t:5.82,value:[.489,1.151,.243]},
        {t:6.35,value:[.508,1.115,.242]}
    ]),
    keyframes('actor.leftElbow',[{t:0,value:[.489,1.093,-.074]},{t:4.41,value:[.589,.972,.039]}]),
    keyframes('actor.leftElbowWeight',[{t:0,value:.56}]),
    keyframes('actor.leftRotation',[
        {t:0,value:palmOrientation([.1,-1,.07],[-1,.1,0])},
        {t:2.73,value:palmOrientation([.12,.41,.91],[-1,.04,.12])},
        {t:3.56,value:palmOrientation([-.04,.98,.25],[-1,.05,.15])},
        {t:4.82,value:palmOrientation([-.08,.835,.46],[-1,.01,.1])},
        {t:5.84,value:palmOrientation([.02,-.054,1],[-.62,-.73,-.04])}
    ]),
    keyframes('actor.leftRotationWeight',[{t:0,value:0},{t:2.16,value:0},{t:2.97,value:1}]),
    keyframes('actor.leftGrip',[{t:0,value:.19},{t:2.91,value:.14},{t:3.95,value:.29},{t:4.84,value:.235},{t:5.58,value:.09}]),
    keyframes('camera.ipd',[{t:0,value:.047},{t:1.12,value:.028},{t:2.75,value:.024},{t:3.8,value:.054},{t:5.28,value:.051}]),
    keyframes('style.blur',[{t:0,value:4.8},{t:1.35,value:4.2},{t:2.71,value:3.1},{t:3.69,value:2.4},
        {t:4.78,value:4.7},{t:5.34,value:3.8},{t:6.24,value:6.5}]),
    keyframes('light.direction',[{t:0,value:[-.9,.83,.68]},{t:6.35,value:[-.72,.81,.65]}]),
    keyframes('light.power',[{t:0,value:1.65},{t:2.16,value:1.43},{t:3.81,value:1.48},{t:6.32,value:1.87}]),
    keyframes('light.color',[{t:0,value:[1,.882,.739]}]),
    keyframes('light.ambient',[{t:0,value:.598}]),
    keyframes('light.sky',[{t:0,value:[.525,.728,1.08]}]),
    keyframes('light.rim',[{t:0,value:1.59}]),
    keyframes('style.glow',[{t:0,value:.09},{t:3.13,value:.21},{t:4.17,value:.11}]),
    keyframes('style.contrast',[{t:0,value:1.048}]),
    keyframes('style.saturation',[{t:0,value:.891}]),
    keyframes('style.vignette',[{t:0,value:.29}]),
    keyframes('style.exposure',[{t:0,value:-.04},{t:2,value:.09},{t:4.21,value:-.03},{t:6.35,value:.12}]),
    dolly([
        {t:0,at:[-.267,1.13,.319],yaw:.574,pitch:.255,distance:1.13,fov:30},
        {t:1.04,at:[-.265,1.106,.32],yaw:.369,pitch:.096,distance:.674,fov:25},
        {t:1.97,at:[-.191,1.258,.32],yaw:-.068,pitch:.033,distance:.55,fov:24.3},
        {t:2.54,at:[-.15,1.24,.342],yaw:-.163,pitch:-.021,distance:.543,fov:24.1},
        {t:3.39,at:[.133,1.309,.319],yaw:.38,pitch:.108,distance:1.73,fov:31.5},
        {t:4.19,at:[.155,1.236,.416],yaw:.594,pitch:.147,distance:1.75,fov:31},
        {t:5.28,at:[.215,1.184,.423],yaw:.602,pitch:.522,distance:1.053,fov:25},
        {t:6.35,at:[.128,1.303,.295],yaw:.44,pitch:.135,distance:1.841,fov:31}
    ])
)

export function take(styled=true){
    const shader=armillary()
    return validate({...pressure,cast,world:handPressure(set),tracks:[...motion.tracks],
        ...(styled?{shading:shader,nodes:graph(g=>{
            const person=g.skin('operator')
            const day=g.surface('set',person,g.shadow('key',person))
            const lit=contactShadows(g,day,shader.filters)
            g.display('monitor',g.film('stock',g.custom('blue',g.grade('grade',g.glow('glow',lit)))))
            g.capture('raw',lit)
        })}:{})
    })
}
export default take()
