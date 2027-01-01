import {axisAngle,ensemble,keyframes,parallel,scene,skeleton,type Reach,bodyAnchor,box,dynamic,
        paint,solid,sphere,world,schedule} from '../../authoring/sdk.js'
import {rig} from '../../authoring/companion.js'
import {studio} from '../../authoring/studio.js'
import {palmOrientation} from '../../authoring/motionlib/palms.js'

const material=paint([.51,.21,.07],.39,'metal')
const bar=dynamic(box([-.012,1.167,.381],[.575,.018,.102],material),.251,false)
const set=world({
    objects:{bar,
        ball:solid(sphere([.922,1.206,.362],.046,material)),
        pad:solid(box([.572,1.191,.402],[.24,.032,.142],material,axisAngle([0,0,1],.16)))},
    drives:[{body:'bar',start:0,end:2,maxForce:8,maxTorque:.42,frequencyHz:6,
        keys:[{t:0,position:bar.center,rotation:[0,0,0,1]},
            {t:1,position:[.024,1.283,.486],rotation:axisAngle([0,1,0],.193)},
            {t:2,position:bar.center,rotation:axisAngle([0,1,0],-.184)}]}]
})
const both={start:0,end:2,rotation:palmOrientation([0,0,1],[0,1,0])}
if(false){
    // @ts-expect-error only a rigid target can supply a solid surface
    const bad:Reach={actor:'$lead',hand:'left',target:{actor:'other',point:'eyes'},surface:{},...both}
    void bad
}
const hand={skeleton:skeleton(rig,{}),motion:parallel(
    keyframes('actor.feet',[{t:0,value:[.747,0,.036]}]),
    keyframes('actor.leftGrip',[{t:0,value:.014},{t:1.07,value:.159},{t:2,value:.072}]),
    keyframes('actor.rightGrip',[{t:0,value:.028}]))}
export default scene({...studio,world:set,duration:2,history:0,on:[],
    timeline:[{t:0,position:[-.238,1.17,.278],grip:false}],
    motion:parallel(
        keyframes('actor.reachAssist',[{t:0,value:1}]),
        keyframes('actor.leftGrip',[{t:0,value:.037},{t:1.37,value:.148},{t:2,value:.021}]),
        keyframes('actor.rightGrip',[{t:0,value:.02},{t:1.52,value:.147}])
    ),
    cast:ensemble({other:hand},[],{
        reaches:[
            {actor:'other',hand:'left',...both,surface:{},
                target:bodyAnchor(set,'ball',{offset:[0,.081,0]})},
            {actor:'other',hand:'right',...both,surface:{gap:.001},
                target:bodyAnchor(set,'pad',{space:'body',offset:[0,.048,-.016]})},
            {actor:'$lead',hand:'right',...both,surface:{},
                target:bodyAnchor(set,'bar',{space:'body',offset:[-.17,.023,0]})},
            {actor:'$lead',hand:'left',...both,surface:{travel:.036},
                target:bodyAnchor(set,'bar',{space:'body',offset:[.17,.051,-.021]})}
        ],
        framing:[{start:0,end:2,pivot:{actor:'$lead',point:'leftHand'}}]
    }),
    sequence:schedule({time:[{at:0,animation:0},{at:1.48,animation:2},{at:2,animation:1.2}]})
})
