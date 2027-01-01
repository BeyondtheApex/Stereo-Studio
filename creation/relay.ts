import {scene,keyframes,parallel,box,dynamic,paint,solid,world,sphere,yaw,schedule,dolly} from '../authoring/sdk.js'
import {studio} from '../authoring/studio.js'
import {loft,desk,interior,day,top} from './sets/loft.js'

const work=loft()
const base=work.physics
const mint=paint([.12,.44,.37],.36,'ceramic')
const red=paint([.61,.073,.038],.37,'metal')
const set=world({
    physics:{hand:base.hand,table:top},
    lights:day,scenery:[...interior(),...desk(top)],
    objects:{
        die:dynamic(box([-.27,1.04,.32],[.1,.1,.1],mint,yaw(.16)),.18),
        marble:dynamic(sphere([.14,1.045,.43],.055,red),.11,false),
        stop:solid(box([.53,1.041,.44],[.038,.102,.35],paint([.16,.075,.041],.36,'wood'),yaw(-.045)))
    },
    forces:[
        {body:'marble',start:2.22,end:2.32,force:[.84,0,0],torque:[0,0,-.013]}
    ]
})
export default scene({
    ...studio,world:set,duration:4.7,
    timeline:[
        {t:0,position:[-.40,1.18,.23],grip:false},
        {t:.75,position:[-.27,1.134,.32],grip:true},
        {t:1.05,position:[-.27,1.134,.32],grip:true},
        {t:1.52,position:[-.20,1.34,.32],grip:true},
        {t:1.85,position:[-.20,1.34,.32],grip:true},
        {t:2.9,position:[-.07,1.27,.32],grip:false},
        {t:3.49,position:[-.26,1.19,.32],grip:false},
        {t:4.7,position:[-.40,1.18,.23],grip:false}
    ],
    sequence:schedule({
        ownership:[{at:0,until:1.85,owner:'timeline'},{at:1.85,until:2.90,owner:'replay'}],
        replay:[
            {at:1.85,position:[-.20,1.34,.32],grip:true},
            {at:1.98,position:[-.17,1.32,.32],grip:true},
            {at:2.09,position:[-.14,1.28,.32],grip:true},
            {at:2.21,position:[-.11,1.23,.32],grip:true},
            {at:2.36,position:[-.11,1.134,.32],grip:true},
            {at:2.53,position:[-.11,1.134,.32],grip:false},
            {at:2.69,position:[-.097,1.215,.32],grip:false},
            {at:2.79,position:[-.07,1.27,.32],grip:false}
        ],
        markers:[{at:0,name:'start'},{at:1.85,name:'takeover'},{at:2.22,name:'push'},{at:2.90,name:'return'}],
        support:{mass:65,holdMass:.18,coupling:.67},
        sensor:{response:[.80,.16,.04,.09,.84,.07,.04,.16,.80],fullWellElectrons:32000,shotNoise:true,
            iso:200,exposureSeconds:1/48,fNumber:3.2,focalLengthMm:42,seed:81}
    }),
    motion:parallel(
        keyframes('actor.lookWeight',[{t:0,value:.70}]),
        keyframes('actor.lookAt',[{t:0,value:[-.27,1.07,.32]},{t:1.52,value:[-.20,1.24,.32]},
            {t:2.24,value:[-.10,1.07,.32]},{t:3.04,value:[.42,1.09,.43]}]),
        keyframes('light.power',[{t:0,value:2.45}]),
        keyframes('style.exposure',[{t:0,value:-.25}]),
        dolly([
            {t:0,at:[-.13,1.23,.13],yaw:.34,pitch:.19,distance:1.86,fov:33},
            {t:2.05,at:[-.057,1.27,.19],yaw:.19,pitch:.154,distance:1.59,fov:34},
            {t:4.7,at:[.084,1.194,.17],yaw:-.12,pitch:.253,distance:1.85,fov:34}
        ])
    )
})
