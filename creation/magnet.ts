import {axisAngle,keyframes,parallel,scene,skeleton,type Vec3,type HandKey,box,dynamic,paint,solid,
        sphere,tube,world,type Instance,drivePath,schedule,dolly} from '../authoring/sdk.js'
import {studio} from '../authoring/studio.js'
import {rig} from '../authoring/rig.js'
import {face,blink,expression,glance,smile} from '../authoring/motionlib/expressions.js'
import {desk,interior,top,day} from './sets/loft.js'

// Two objects yield to one field. Gravity, the grasp, and collisions all
// compete with the animated targets. No object pose is overwritten.
const home:Vec3=[-.40,1.18,.23]
const grasp:Vec3=[-.27,1.163,.32]
const gold=paint([.72,.38,.082],.31,'metal')
const blue=paint([.016,.098,.111],.33,'ceramic')
const white=paint([.90,.648,.261],.41,'emissive')
const y=top.top
const detail:Instance[]=[]
const point=(u:number):Vec3=>[.305+.197*Math.cos(u),y+.025,.498+.197*Math.sin(u)]
for(let i=0;i<52;i++){
    const u=2*Math.PI/52*i
    detail.push(tube(point(u),point(u+2*Math.PI/52),.0033,i%4?gold:white,8))
}
for(let i=0;i<3;i++){
    const h=y+.025+.011*i,w=.093-i*.012
    detail.push(tube([.305,h,.498],[.305,h+.011,.498],w,i===1?gold:blue,64))
}
export const set=world({
    physics:{table:top,hand:{at:home,radius:.04},
        prop:{at:[-.27,y+.065,.32],radius:.065,color:[.084,.356,.392],finish:'inlaid'}},
    lights:{...day,points:[...day.points,
        {at:[.284,1.145,.505],rgb:[1,.486,.163],radius:.21,power:.012}]},
    scenery:[...interior(),...desk(top),...detail],
    objects:{
        housing:solid(box([.305,y+.012,.498],[.435,.024,.435],blue)),
        core:solid(box([.305,y+.0405,.498],[.092,.033,.092],gold)),
        needle:dynamic(box([.305,y+.074,.498],[.14,.032,.035],gold),.057,false),
        pinA:sphere([.492,y+.048,.482],.024,gold),
        pinB:sphere([.118,y+.048,.482],.024,gold)
    },
    parts:{
        needle:[
            // Parent-local meshes are compiled into the existing draw batch.
            // A 2 mm inlay and end caps have no additional dynamic bodies.
            box([0,.003,-.0176],[.132,.004,.0018],blue),
            box([0,.003,.0176],[.132,.004,.0018],blue),
            box([.064,0,0],[.0125,.0325,.0355],white),
            box([-.064,0,0],[.0125,.0325,.0355],blue),
            tube([0,-.028,0],[0,-.0155,0],.022,gold,36),
            tube([0,-.014,0],[0,.0155,0],.032,blue,48),
            tube([0,-.004,0],[0,.003,0],.0324,gold,48)
        ]
    },
    drives:[
        {body:'$prop',start:1.8,end:5.48,maxForce:5.2,frequencyHz:4.4,dampingRatio:.68,keys:[
            {t:1.8,position:[-.187,1.234,.324]},{t:2.54,position:[.117,1.27,.39]},
            {t:3.026,position:[.162,1.258,.415]},{t:3.65,position:[.31,1.36,.48]},
            {t:4.29,position:[.357,1.332,.52]},{t:4.91,position:[.308,1.215,.499]},
            {t:5.42,position:[.305,1.143,.498]}
        ]},
        {body:'needle',start:1.69,end:5.4,maxForce:1.4,maxTorque:.018,frequencyHz:6.6,
            keys:drivePath(1.69,5.4,30,(_t,u)=>({
                position:[.305,y+.074+.014*Math.sin(u*Math.PI),.498],
                rotation:axisAngle([0,1,0],(u*u*(3-2*u))*Math.PI*4)
            }))}
    ]
})
const hand=(t:number,position:Vec3,grip=false):HandKey=>({t,position,grip})
export default scene({
    ...studio,world:set,on:[],duration:6.35,samples:4,
    timeline:[
        hand(0,home),hand(.52,[-.268,1.245,.32]),hand(.84,grasp,true),hand(1.05,grasp,true),
        hand(1.62,[-.189,1.335,.324],true),hand(1.88,[-.186,1.34,.324],true),
        hand(2.28,[-.132,1.366,.345],true),hand(2.62,[-.171,1.318,.348],true),
        hand(2.99,[-.114,1.355,.396],true),hand(3.064,[-.108,1.35,.40]),
        hand(3.33,[-.156,1.401,.382]),hand(3.72,[-.241,1.33,.273]),
        hand(4.25,[-.292,1.131,.294]),hand(5.08,[-.31,1.026,.334]),hand(6.35,[-.31,1.026,.334])
    ],
    sequence:schedule({
        support:{reaction:'grip',coupling:1.7,recoveryHz:1.22},
        markers:[{at:.84,name:'lift'},{at:1.8,name:'pull'},{at:3.064,name:'release'},{at:5.48,name:'settle'}]
    }),
    skeleton:skeleton(rig,{expressions:face(rig,[
        glance(.01,-.20,-.54,.27),...blink(.49,.17),
        expression(1.96,{browRaiseLeft:.58,browRaiseRight:.44},.20,.68,.54),
        glance(2.18,.67,-.21,.31),...blink(2.41,.174),glance(2.74,-.26,-.24,.20),
        glance(3.28,.39,-.21,.184),...blink(4.02,.20),smile(4.36,.81,.96),...blink(5.68,.21)
    ])}),
    motion:parallel(
        keyframes('actor.rightElbow',[{t:0,value:[-.453,.966,.03]},{t:1.4,value:[-.436,.992,-.062]},
            {t:2.62,value:[-.455,.998,-.021]},{t:3.57,value:[-.461,1.005,-.038]},
            {t:4.27,value:[-.452,.957,.023]},{t:6.35,value:[-.43,.932,-.035]}]),
        keyframes('actor.rightElbowWeight',[{t:0,value:.72},{t:1.4,value:.39},{t:3.62,value:.4},{t:4.4,value:.67}]),
        keyframes('actor.leftWeight',[{t:0,value:0}]),
        keyframes('actor.lookWeight',[{t:0,value:.74}]),
        keyframes('actor.trackEyes',[{t:0,value:true}]),
        keyframes('actor.lookAt',[{t:0,value:[-.32,1.06,.36]},{t:1.75,value:[-.16,1.251,.35]},
            {t:2.03,value:[-.14,1.244,.37]},{t:2.41,value:[.29,1.14,.51]},
            {t:2.89,value:[-.089,1.257,.438]},{t:3.46,value:[.26,1.3,.483]},
            {t:4.31,value:[.35,1.31,.56]},{t:5.37,value:[.31,1.10,.51]},
            {t:5.81,value:[.305,1.1,.48]},{t:6.28,value:[.906,1.678,2.16]}]),
        keyframes('light.power',[{t:0,value:2.23}]),
        keyframes('style.exposure',[{t:0,value:-.19}]),
        dolly([
            {t:0,at:[-.058,1.324,.241],yaw:-.271,pitch:.098,distance:2.156,fov:31},
            {t:1.53,at:[-.098,1.318,.261],yaw:-.242,pitch:.103,distance:1.813,fov:30},
            {t:2.79,at:[.005,1.28,.274],yaw:-.07,pitch:.179,distance:1.758,fov:29},
            {t:3.89,at:[.134,1.289,.324],yaw:.21,pitch:.162,distance:1.854,fov:31},
            {t:5.41,at:[.173,1.258,.428],yaw:.37,pitch:.264,distance:1.777,fov:32},
            {t:6.35,at:[.031,1.353,.23],yaw:.426,pitch:.152,distance:2.145,fov:31}
        ])
    )
})
