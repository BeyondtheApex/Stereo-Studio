import {scene,world} from '../../authoring/sdk.js'
import {studio} from '../../authoring/studio.js'
import {day,desk,interior,top} from '../../creation/sets/loft.js'

// Keep the original graph, timeline and room. No world solver or contact rules.
export const visual=(program:typeof studio)=>scene({...program,world:world({
    lights:day,objects:{},scenery:[...interior(),...desk(top)]
}),on:[]})
export default visual(studio)
