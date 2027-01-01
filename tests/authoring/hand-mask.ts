import {graph,validate,shading,bind} from '../../authoring/sdk.js'
import {showHands} from './programs.js'
import film from '../../creation/tidelight.js'

// Skin and material tags must work on both arms with no tracked hand proxy.
// Keep the same lift, wrist rolls and finger contacts as the published film.
export default validate({...film,skeleton:{...film.skeleton,handDetail:'closeup'},
    shading:shading({},()=>({surface:bind(showHands,{})})),
    nodes:graph(g=>{
        const actor=g.skin('hands')
        const lit=g.surface('masks',actor,g.shadow('depth',actor))
        g.display('monitor',lit)
        g.capture('raw',lit)
    })
})
