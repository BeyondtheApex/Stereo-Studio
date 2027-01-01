import {engravedSurface,engravedFinish} from './programs.js'
import {animate,shading,bind,type UniformCurve} from '../../authoring/sdk.js'
import {contactLight,type OcclusionOptions} from './contact-light.js'

/** Enamel and luminous brass. The engraving is in the object's local
 * coordinates so the meridians turn with a physically spinning sphere.
 * Packed uniforms can be keyed, held constant, or reused in other films. */
export function armillary({
    power=animate(.11,{t:1.38,value:.31},{t:2.94,value:.83},{t:3.16,value:1.38},
        {t:3.92,value:.72},{t:5.28,value:.36},{t:5.59,value:1.13},{t:6.26,value:.18}),
    density=1.42,quality='balanced'
}:{power?:number|UniformCurve<number>;density?:number;quality?:OcclusionOptions['quality']}={}){
    return shading({power,density,amber:[1,.6,.19],azure:[.105,.55,1],patina:[.46,.737,.84]},u=>({
        surface:bind(engravedSurface,{power:u.power,amber:u.amber,azure:u.azure,patina:u.patina}),
        finish:bind(engravedFinish,{azure:u.azure}),
        filters:contactLight({radius:.055,strength:u.density,quality})
    }))
}
