import {graph,validate,shading,masked,bind} from '../../authoring/sdk.js'
import focus from '../../creation/filigree-focus.js'
import {skinProbe} from '../authoring/programs.js'
import {handZone} from '../../creation/styles/programs.js'
import {skinResponse} from '../../creation/styles/skin-response.js'

if(!focus.shading)throw new Error('Missing material')
for(const bad of [{coating:1.1},{relief:NaN},{relief:-.01},{warmth:Infinity},{contact:1.1}]){
    let accepted=false
    try{skinResponse(focus.shading,bad);accepted=true}catch{}
    if(accepted)throw new Error('Accepted out-of-range skin coefficients')
}

const probe=shading({},()=>({
    surface:masked(bind(skinProbe,{}),bind(handZone,{}))
}))
export default validate({...focus,shading:probe,
    output:{...focus.output,exr:true,dng:false,preview:false,exposureEV:0},
    nodes:graph(g=>{
        const body=g.skin('watchmaker')
        const stage=g.surface('set',body,g.shadow('window',body))
        g.capture('probe',stage)
        g.display('show',stage)
    })
})
