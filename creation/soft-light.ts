import {graph,scene,shading} from '../authoring/sdk.js'
import {film,score} from './late-train.js'
import {contactLight,contactShadows,type OcclusionOptions} from './styles/contact-light.js'

/** Keep every camera, movement, material, post effect and light from Late Train.
 * Switching the contact layer is sufficient to build a paired performance test. */
export function relight(quality:OcclusionOptions['quality']='balanced',enabled=true){
    const shader=shading({radius:.079,density:1.47},u=>({
        filters:contactLight({radius:u.radius,strength:u.density,quality})
    }))
    return scene({...film,samples:4,skeleton:score.skeleton,shading:shader,
        nodes:graph(g=>{
            const skin=g.skin('costume')
            const day=g.surface('daylight',skin,g.shadow('sun',skin))
            const light=enabled?contactShadows(g,day,shader.filters):day
            g.display('screen',g.film('print',g.custom('afterglow',g.grade('warm',g.glow('sunset',light)))))
            g.capture('negative',light)
        })
    })
}
export default relight()
