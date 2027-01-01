import {bindings} from '../../../authoring/sdk.js'
import {packPointLight} from '../../../authoring/standard/records.js'
import mixed from './Bindings.js'
import {key,points} from './Light.js'

const unit='actors'
export default bindings({
    casts:mixed.casts,runtime:mixed.runtime,
    headset:[{unit,port:'tracked.views',order:[0,1]}],
    tables:[{unit,port:points.name,stride:points.stride,samples:[
        {t:0,words:packPointLight(key)},
        {t:.09,words:packPointLight({...key,at:[.85,1.2,-.35],color:[1,.45,.18],intensity:8})}
    ]}],
    physics:{unit,port:'poses',fixedHz:120,duration:1,world:{
        version:1,physics:{},instances:[{
            name:'driver',center:[-.4,1.18,.23],geometry:{kind:'box',size:[.05,.05,.05]},
            paint:{rgb:[1,1,1],finish:'matte',roughness:.5},mass:.5,grab:false
        }],
        forces:[{id:1,body:'driver',start:.009,end:.091,force:[8,0,0]}]
    }}
})
