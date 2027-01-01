import {axisAngle,ensemble,keyframes,parallel,scene,skeleton,type Vec3,paint,bodyAnchor,solid,
        sphere,world} from '../../authoring/sdk.js'
import {rig} from '../../authoring/companion.js'
import {studio} from '../../authoring/studio.js'

// Roll the palm across a 44 mm ball between two finger pads. Tiny changes
// in orientation change the closest triangle several times per stroke.
const metal=paint([.512,.27,.119],.18,'metal')
const ball=(x:number)=>solid(sphere([x,1.168,.346],.022,metal))
const set=world({objects:{a:ball(-.26),b:ball(.26)}})
const duration=4
const offset:Vec3=[0,.039,-.031]
const common={start:0,end:duration,surface:{travel:.031}}
const turns=Array.from({length:21},(_,i)=>({t:duration*i/20,
    value:axisAngle([1,0,0],Math.PI/2+.228*Math.sin(Math.PI*i/5)),ease:'linear' as const}))
export default scene({...studio,world:set,duration,history:0,on:[],skeleton:skeleton(rig,{}),
    timeline:[{t:0,position:[-.26,1.207,.315],grip:false}],
    motion:parallel(
        keyframes('actor.rightGrip',[{t:0,value:.06}]),
        keyframes('actor.leftGrip',[{t:0,value:.03}]),
        keyframes('actor.rightRotation',turns),keyframes('actor.leftRotation',turns),
        keyframes('actor.leftRotationWeight',[{t:0,value:1}]),
        keyframes('actor.rightRotationWeight',[{t:0,value:1}])
    ),
    cast:ensemble({},[],{reaches:[
        {actor:'$lead',hand:'right',...common,target:bodyAnchor(set,'a',{offset})},
        {actor:'$lead',hand:'left',...common,target:bodyAnchor(set,'b',{offset})}
    ]})
})
