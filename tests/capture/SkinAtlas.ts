import {graph,validate,shading,masked,bind} from '../../authoring/sdk.js'
import focus from '../../creation/filigree-focus.js'
import {skinAtlas} from '../authoring/programs.js'
import {handZone} from '../../creation/styles/programs.js'

// A binary16 fraction within one of 32x32 tiles preserves about 1/32
// of a source texel at 2048². Scale tile IDs by 1/16 so all values fit
// exactly in binary16 below the surface shader's 100-radiance clamp.
const atlas=shading({},()=>({
    surface:masked(bind(skinAtlas,{}),bind(handZone,{}))
}))
export default validate({...focus,shading:atlas,
    output:{...focus.output,exr:true,dng:false,preview:false,exposureEV:0},
    nodes:graph(g=>{
        const body=g.skin('watchmaker')
        const stage=g.surface('set',body,g.shadow('window',body))
        g.capture('coordinates',stage)
        g.display('show',stage)
    })
})
