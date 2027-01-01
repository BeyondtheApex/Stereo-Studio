import {ensemble,keyframes,parallel,scene,skeleton,world,box,dynamic,paint,bodyAnchor,schedule} from '../../authoring/sdk.js'
import {rig} from '../../authoring/companion.js'
import {studio} from '../../authoring/studio.js'

const bar=dynamic(box([-.08,1.19,.53],[.43,.03,.044],paint([.7,.1,.16])),.175,false)
export const set=world({objects:{bar},drives:[{
    body:'bar',start:0,end:2,maxForce:14,maxTorque:.75,frequencyHz:8,
    keys:[{t:0,position:bar.center,rotation:[0,0,0,1]},
        {t:1,position:[.08,1.32,.57],rotation:[0,0,0,1]},
        {t:2,position:bar.center,rotation:[0,0,0,1]}]
}]})
const common={start:.12,end:1.86}
const key=(x:number)=>bodyAnchor(set,'bar',{offset:[x,.04,0]})
const helper={skeleton:skeleton(rig,{}),motion:parallel(
    keyframes('actor.feet',[{t:0,value:[.55,0,.11]}]),
    keyframes('actor.reachAssist',[{t:0,value:.8}]))}
export default scene({...studio,world:set,duration:2,history:0,on:[],
    timeline:[{t:0,position:[-.36,1.12,.15],grip:false}],
    motion:parallel(
        keyframes('actor.reachAssist',[{t:0,value:1}]),
        keyframes('actor.reachReserve',[{t:0,value:.029}]),
        keyframes('actor.reachSoftness',[{t:0,value:.007}]),
        keyframes('actor.reachBend',[{t:0,value:.49}]),
        keyframes('actor.reachTurn',[{t:0,value:.42}]),
        keyframes('actor.reachShoulder',[{t:0,value:.3}])
    ),
    cast:ensemble({other:helper},[],{reaches:[
        {actor:'other',hand:'left',...common,target:{actor:'$lead',point:'eyes'}},
        {actor:'other',hand:'right',...common,target:{actor:'$lead',point:'rightShoulder'}},
        {actor:'$lead',hand:'left',...common,target:key(.167)},
        {actor:'$lead',hand:'right',start:.12,end:1.41,target:key(-.167)},
        {actor:'$lead',hand:'right',start:1.41,end:1.86,target:{actor:'$lead',point:'rightSole',offset:[-.07,1.21,.40]}}
    ]}),
    sequence:schedule({time:[{at:0,animation:0},{at:1.6,animation:2},{at:2,animation:1.2}]})
})
