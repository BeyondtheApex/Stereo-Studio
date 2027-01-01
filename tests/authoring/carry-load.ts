import {scene,type Vec3,box,solid,dynamic,world,paint,driveReaction,type Drive} from '../../authoring/sdk.js'
import {studio} from '../../authoring/studio.js'

// The motion targets are applied to supporting bodies only. The tray must
// acquire velocity, pitch and height from contact, and fall if unsupported.
const pigment=paint([.26,.48,.62],.36,'ceramic')
const carrier=paint([.84,.47,.11],.35,'metal')
const base=paint([.21,.105,.044],.55,'wood')
const dock=(z:number)=>solid(box([0,.517,z],[.166,1.034,.213],base))
const palm=(x:number)=>dynamic(box([x,.974,.376],[.079,.034,.131],carrier),.32,false)
const objects={
    tray:dynamic(box([0,1.0522,.376],[.51,.036,.219],pigment),.68,false),
    left:palm(.174),right:palm(-.174),start:dock(.376),finish:dock(1.076)
}
function lift<K extends 'left'|'right'>(body:K):Drive<K>{
    const at=(t:number,y:number,z:number)=>{
        const position:Vec3=[objects[body].center[0],y,z]
        return {t,position,rotation:[0,0,0,1] as const}
    }
    return {body,start:0,end:6,frequencyHz:27,dampingRatio:1,maxForce:35,maxTorque:1.8,
        followVelocity:true,keys:[
            at(0,.974,.376),at(.41,.974,.376),at(1,1.017,.376),
            at(1.83,1.171,.376),at(2.04,1.171,.376),at(3.0,1.171,.726),at(3.96,1.171,1.076),
            at(4.23,1.171,1.076),at(5,1.017,1.076),at(5.61,.974,1.076),at(6,.974,1.076)
        ]}
}
const set=world({objects,drives:[lift('left'),lift('right')]})
if(false){
    // @ts-expect-error The tray has no actuator.
    driveReaction(set,'tray')
    // @ts-expect-error An empty combination cannot provide feedback.
    driveReaction(set)
}
export default scene({...studio,duration:6,on:[],timeline:[{t:0,position:[-.3,1,.25],grip:false}],
    world:set,sequence:{support:{reaction:driveReaction(set,'left','right'),allowStep:false}}})
