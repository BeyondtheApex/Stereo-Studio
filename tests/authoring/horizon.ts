import {graph,scene,shading,raster} from '../../authoring/sdk.js'
import {film,score} from '../../creation/late-train.js'
import {cones} from './programs.js'

// Scan both sides of a spherical cap across the geometric horizon.
// The second eye works at a different scale and translated origin.
const formula=shading({},()=>({filters:{cones:raster(cones,{})}}))
export default scene({...film,samples:1,shading:formula,skeleton:score.skeleton,
    nodes:graph(g=>{
        const skin=g.skin('mesh')
        const image=g.surface('lit',skin,g.shadow('key',skin))
        const field=g.filter('integral',formula.filters.cones,image)
        g.display('preview',g.grade('response',field))
        g.capture('test',field)
    })
})
