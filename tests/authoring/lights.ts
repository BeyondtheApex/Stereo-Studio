import {axisAngle,keyframes,parallel,scene,box,dynamic,paint,solid,sphere,world,type Light,dolly} from '../../authoring/sdk.js'
import {studio} from '../../authoring/studio.js'

const ceramic=paint([.36,.33,.29],.52)
const stand=solid(box([-.235,1.09,.32],[.14,.092,.056],ceramic,axisAngle([0,1,0],-.54)))
const arm=dynamic(box([.156,1.2,.37],[.126,.03,.052],ceramic),.2,false)
const objects={stand,pin:sphere([-.235,1.16,.32],.024,ceramic),arm}
const left={at:[-.019,.18,.062],radius:.048,rgb:[1,.127,.008],power:.16,body:'stand'} as const
const right={at:[.148,.009,.115],radius:.069,rgb:[.029,.394,1],power:.163,body:'arm'} as const
const blank:Light={at:[0,0,0],radius:.2,rgb:[.25,.59,.4],power:0}
const frame={focus:[0,1.18,.29],halfWidth:1.24} as const
if(false){
    // @ts-expect-error a visual-only pin is not a rigid body
    world({objects,lights:{...frame,points:[{...left,body:'pin'}]}})
    // @ts-expect-error no hand in this physical world
    world({objects,lights:{...frame,points:[{...left,body:'$hand'}]}})
}
const set=world({
    objects,scenery:[box([0,1.25,.153],[2.2,2.1,.045],ceramic)],
    lights:{...frame,points:[blank,left,blank,blank,blank,blank,blank,right]},
    drives:[{body:'arm',start:0,end:2,frequencyHz:6,maxTorque:.2,maxForce:8,
        keys:[{t:0,position:arm.center,rotation:[0,0,0,1]},
              {t:1,position:[-.012,1.27,.4],rotation:axisAngle([0,1,0],1.21)},
              {t:2,position:[.158,1.215,.37],rotation:axisAngle([0,1,0],2.56)}]}]
})
export default scene({...studio,world:set,duration:2,history:0,on:[],
    timeline:[{t:0,position:[-.38,1,.15],grip:false}],
    motion:parallel(dolly([{t:0,at:[0,1.22,.234],yaw:.094,pitch:.06,distance:1.24,fov:29}]),
        keyframes('actor.feet',[{t:0,value:[0,0,-1.35]}]),
        keyframes('actor.leftWeight',[{t:0,value:0}]),keyframes('actor.rightWeight',[{t:0,value:0}]),
        keyframes('light.power',[{t:0,value:.3}]),keyframes('light.ambient',[{t:0,value:.1}]))
})
