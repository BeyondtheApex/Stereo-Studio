import {graph,validate,pointSpread,raster,shading} from '../../authoring/sdk.js'
import studio from '../../authoring/studio.js'
import {wedge} from '../authoring/programs.js'

// Neighboring exactly representable half values force midpoint ties at
// both signs and around the smallest positive normal. Blue tests [1, 2].
const model=shading({},()=>({filters:{
    wedge:raster(wedge,{}),
    midpoint:pointSpread([[0,0,1],[1,0,1]],'nearestEven')
}}))
export default validate({...studio,shading:model,
    output:{...studio.output,dng:false,preview:false},
    nodes:graph(g=>{
        const actor=g.skin('actor')
        const clear=g.surface('surface',actor,g.shadow('key',actor))
        const wedge=g.filter('pairs',model.filters.wedge,clear)
        g.capture('test',g.filter('halves',model.filters.midpoint,wedge))
        g.display('display',clear)
    })
})
