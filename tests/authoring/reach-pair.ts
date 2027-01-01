// The same moving point and reach interval, authored once for two bodies.
import {bodyAnchor,ensemble,keyframes,parallel,scene,skeleton} from '../../authoring/sdk.js'
import {rig} from '../../authoring/rig.js'
import {rig as other} from '../../authoring/companion.js'
import {studio} from '../../authoring/studio.js'
import {set} from './reach-chain.js'

const reach={start:.05,end:1.95,target:bodyAnchor(set,'bar',{offset:[0,.04,0]})}
const approach=(x:number,height:number)=>parallel(
    keyframes('actor.height',[{t:0,value:height}]),
    keyframes('actor.feet',[
        {t:0,value:[x,0,.15]},{t:.42,value:[x,0,.15]},
        {t:.92,value:[x,0,-.6]},{t:1.08,value:[x,0,-.6]},
        {t:1.58,value:[x,0,.15]},{t:2,value:[x,0,.15]}
    ])
)
export default scene({...studio,world:set,duration:2,history:0,on:[],
    timeline:[{t:0,position:[-.36,1.12,.15],grip:false}],
    skeleton:skeleton(rig,{}),motion:approach(-.27,rig.height),
    cast:ensemble({other:{skeleton:skeleton(other,{}),motion:approach(.27,other.height)}},[],{
        reaches:[
            {actor:'$lead',hand:'left',...reach},
            {actor:'other',hand:'right',...reach}
        ]
    })
})
