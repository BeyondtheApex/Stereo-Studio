import {axisAngle,keyframes,parallel,scene,skeleton,type Vec3,box,dynamic,paint,solid,sphere,world,
        type Vec2,schedule,dolly} from '../authoring/sdk.js'
import {studio} from '../authoring/studio.js'
import {rig} from '../authoring/rig.js'
import {face,blink,expression,glance,smile} from '../authoring/motionlib/expressions.js'
import {desk,interior,cup,cushion,top,day} from './sets/loft.js'

// A single unstable tile supplies all the energy. No simulated body gets animation keys.
const colors:Vec3[]=[[.04,.138,.16],[.043,.344,.323],[.96,.63,.218],[.73,.173,.07]]
const tiles=Object.fromEntries(Array.from({length:13},(_,i)=>{
    const theta=i===0?-.495:0
    const y=top.top+.074*Math.cos(theta)+.012*Math.abs(Math.sin(theta))+.0003
    return [`tile_${i}`,dynamic(box([-.553+.069*i,y,.65],[.024,.148,.071],
        paint(colors[Math.floor(i*4/13)]!,.32,'ceramic'),axisAngle([0,0,1],theta)),.066,false)]
}))
const basin:Vec2=[.452,.389],mat:Vec2=[-.396,.384]
export const cascade=world({
    physics:{table:top,pad:{center:mat,enabled:true},fluid:{center:basin,enabled:true}},
    lights:day,scenery:[...interior(),...desk(top),...cup(basin,top.top),...cushion(mat,top.top)],
    objects:{
        ...tiles,
        marble:dynamic(sphere([.389,top.top+.041,.65],.04,paint([.62,.085,.032],.19,'metal'),64),.074,false),
        stop:solid(box([.58,top.top+.039,.65],[.027,.078,.194],paint([.056,.109,.114],.28,'metal'))),
        bead:dynamic(sphere([mat[0],1.34,mat[1]],.034,paint([.96,.515,.172],.26,'metal'),48),.072,false)
    }
})
export default scene({
    ...studio,world:cascade,on:[],duration:4,samples:4,timeline:[{t:0,position:[-.25,.85,.12],grip:false}],
    sequence:schedule({markers:[{at:0,name:'start'},{at:2.4,name:'reaction'}]}),
    skeleton:skeleton(rig,{expressions:face(rig,[
        glance(.01,-.58,-.26,.14),...blink(.092,.166),
        glance(.52,.51,-.23,.38),expression(.6,{browRaiseLeft:.53,browRaiseRight:.45},.18,.37,.63),
        ...blink(1.25,.19),smile(1.29,.53,1.66),glance(2.06,-.16,.10,.43),...blink(2.61,.19),
        smile(2.72,.84,.49),glance(3.49,.32,-.33,.24)
    ])}),
    motion:parallel(
        keyframes('actor.rightWeight',[{t:0,value:0}]),
        keyframes('actor.leftWeight',[{t:0,value:0}]),
        keyframes('actor.lookWeight',[{t:0,value:.84}]),
        keyframes('actor.lookAt',[{t:0,value:[-.51,1.06,.68]},{t:.44,value:[-.18,1.04,.7]},
            {t:1.13,value:[.44,1.04,.68]},{t:1.85,value:[.51,1.04,.68]},
            {t:2.32,value:[-.09,1.6,1.42]},{t:3.37,value:[-.05,1.61,1.47]},{t:3.9,value:[.39,1.13,.74]}]),
        keyframes('light.power',[{t:0,value:2.38}]),
        keyframes('style.exposure',[{t:0,value:-.24}]),
        dolly([
            {t:0,at:[-.069,1.207,.42],yaw:-.499,pitch:.218,distance:1.945,fov:30},
            {t:1.32,at:[.075,1.21,.50],yaw:-.163,pitch:.208,distance:1.84,fov:30},
            {t:2.03,at:[.107,1.225,.42],yaw:-.08,pitch:.136,distance:1.87,fov:30},
            {t:3.26,at:[.016,1.369,.16],yaw:.089,pitch:.067,distance:2.16,fov:31},
            {t:4,at:[0,1.348,.114],yaw:.155,pitch:.095,distance:2.28,fov:31}
        ])
    )
})
