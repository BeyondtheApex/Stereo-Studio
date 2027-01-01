import {graph,validate,lensFilters,raster,shading} from '../../authoring/sdk.js'
import studio from '../../creation/filigree-focus.js'
import {signedRadius} from '../authoring/programs.js'

// Half-resolution signed radius. Re-expand nearest cells onto the exact
// full-size pixel grid so EXR Z supplies a separate depth reference.
const model=shading({},()=>({filters:{
    pupil:lensFilters({focalLengthMm:60,fNumber:5.6,maxRadius:.023}).pupil,
    signedRadius:raster(signedRadius,{})
}}))
export default validate({...studio,shading:model,
    output:{...studio.output,dng:false,preview:false},
    nodes:graph(g=>{
        const body=g.skin('actor')
        const stage=g.surface('stage',body,g.shadow('key',body))
        const pupil=g.filter('pupil',model.filters.pupil,stage)
        g.capture('test',g.filter('radius',model.filters.signedRadius,pupil))
        g.display('display',stage)
    })
})
