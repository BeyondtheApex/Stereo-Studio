import {graph,keyframes,overrideTracks,validate,lensFilters,throughLens,type Objective,withFilters} from '../authoring/sdk.js'
import plates,{engraver} from './filigree.js'
import {contactShadows} from './styles/contact-light.js'

// A continuous view of the brass globe. The same graded monitor can be
// exported with or without the lens. Raw plates branch before the grade.
const sensor=plates.sequence?.sensor
if(!sensor?.focalLengthMm||!sensor.fNumber)throw new Error('Missing Filigree lens dimensions')
export const macro:Objective={focalLengthMm:sensor.focalLengthMm,fNumber:10,
    maxRadius:.023,scatter:.032,scatterWidth:.019}

export function focusStudy(lens:Objective|null=macro){
    const geometry=lens??macro
    const source=withFilters(engraver,lensFilters(geometry))
    const motion=overrideTracks({duration:plates.duration,tracks:plates.tracks??[]},
        keyframes('style.blur',[{t:0,value:0}]),
        keyframes('style.glow',[{t:0,value:0}]),
        keyframes('style.grain',[{t:0,value:.003}]),
        // Lock both eyes to the same shutter-anchor EV. A hot blue reflection
        // and the warm practical reach the well and ADC limits at different
        // times. Their measured CFA extrema drive this curve, not the monitor.
        keyframes('capture.exposureEV',[{t:0,value:-1.0},{t:1.5,value:-.93},
            {t:1.72,value:-1.93},{t:1.97,value:-2.67},{t:2.2,value:-2.70},
            {t:2.33,value:-2.23},{t:2.55,value:-1.88},{t:3.5,value:-1.80}]),
        keyframes('style.exposure',[{t:0,value:-.26},{t:1.52,value:-.20},
            {t:2.05,value:-.47},{t:2.73,value:-.15}]),
        keyframes('style.saturation',[{t:0,value:.84}]),
        keyframes('style.vignette',[{t:0,value:.385}])
    )
    const sequence={...plates.sequence,sensor:{...plates.sequence?.sensor,
        fNumber:geometry.fNumber,focalLengthMm:geometry.focalLengthMm}}
    return validate({...plates,sequence,shading:source,tracks:[...motion.tracks],nodes:graph(g=>{
        const body=g.skin('watchmaker')
        const stage=g.surface('set',body,g.shadow('window',body))
        const work=contactShadows(g,stage,source.filters)
        const signal=lens?throughLens(g,work,source.filters):work
        g.display('screen',g.film('film',g.custom('stock',g.grade('grade',signal))))
        g.capture('plate',signal)
    })})
}
export default focusStudy()
