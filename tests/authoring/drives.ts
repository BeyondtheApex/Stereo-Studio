import {axisAngle,scene,box,dynamic,paint,solid,sphere,world,drivePath,type Drive,schedule} from '../../authoring/sdk.js'
import {studio} from '../../authoring/studio.js'

const bronze=paint([.682,.342,.115],.30,'metal')
const blue=paint([.019,.33,.44],.34)
const objects={
    cart:dynamic(box([-.42,1.3,.5],[.10,.10,.1],blue),.28,false),
    stop:solid(box([0,1.3,.5],[.06,.72,.32],bronze)),
    wheel:dynamic(box([.45,1.28,.48],[.16,.04,.06],bronze),.17,false),
    cap:sphere([0,1.68,.5],.04,blue)
}
const path=drivePath(0,2,12,(_t,u)=>({position:[-.42+1.6*u,1.3,.5]}))
const cart={body:'cart',clock:'animation',start:0,end:2,frequencyHz:8,maxForce:9,keys:path} satisfies Drive<'cart'>
const q=axisAngle([0,1,0],1)
const wheel={body:'wheel',start:0,end:2.5,frequencyHz:5,maxForce:5,maxTorque:.05,keys:[
    {t:0,position:[.45,1.28,.48],rotation:[0,0,0,1],ease:'linear'},
    {t:1,position:[.45,1.28,.48],rotation:[-q[0],-q[1],-q[2],-q[3]]},
    {t:1.5,position:[.45,1.28,.48],rotation:q,ease:'step'},
    {t:2.25,position:[.45,1.39,.48],rotation:q}
]} satisfies Drive<'wheel'>

if(false){
    // @ts-expect-error names include only dynamic bodies
    world({objects,drives:[{...cart,body:'cap'}]})
    // @ts-expect-error immovable objects cannot be animated by D6 motors
    world({objects,drives:[{...cart,body:'stop'}]})
    // @ts-expect-error unknown body
    world({objects,parts:{other:[objects.cap]}})
    // @ts-expect-error cannot attach to another visual
    world({objects,parts:{cap:[objects.cap]}})
    // @ts-expect-error at least one target is required
    const invalid:Drive={...cart,keys:[{t:0}]}
    // @ts-expect-error invalid clock
    const clock:Drive={...wheel,clock:'display'}
    // @ts-expect-error source must match a hand-side measurement
    schedule({support:{reaction:'body'}})
    void [invalid,clock]
}
function reject(test:()=>unknown,msg:string){
    try{test()}catch(e){if(e instanceof Error&&e.message.includes(msg))return;throw e}
    throw new Error('Failed to reject '+msg)
}
reject(()=>world({objects,drives:[cart,cart]}),'disjoint')
reject(()=>world({objects,drives:[cart,{...cart,start:2,end:3,clock:'physics',keys:[{t:2,position:[0,0,0]}]}]}),'single clock')
reject(()=>world({objects,drives:[{...cart,maxForce:0}]}),'active')
reject(()=>world({objects,drives:[{...wheel,keys:[{t:0,position:[0,0,0],rotation:[0,0,0,0]}]}]}),'rotation length')
reject(()=>world({objects,drives:[{...wheel,keys:[{t:0,position:[1,0,0]}]}]}),'rotation')
reject(()=>world({objects,drives:[{...cart,body:'$prop'}]}),'dynamic body')
reject(()=>schedule({support:{reaction:'grip',holdMass:1}}),'payload')
reject(()=>drivePath(0,100,800,()=>({position:[0,0,0]})),'budget')
export default scene({...studio,duration:2,timeline:[{t:0,position:[0,1,0],grip:false}],on:[],history:0,
    world:world({objects,parts:{wheel:[sphere([.055,.032,0],.021,blue)]},drives:[cart,wheel]}),
    sequence:schedule({time:[{at:0,animation:0},{at:1,animation:1},{at:1.5,animation:1},
        {at:2.5,animation:0},{at:3,animation:0}]})})
