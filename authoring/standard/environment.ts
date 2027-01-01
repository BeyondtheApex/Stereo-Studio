import type {Renderer} from '../renderer.js'
import {check,type Image} from './records.js'

/** Linear equirectangular environment for Panorama.slangh. Bind only to
 * entries that request it. Ordinary templates retain their own lighting. */
export function panorama(g:Renderer,environmentMap:Image){
    const r=g.describe(environmentMap)
    check(r.semantic==='linear'&&r.format.startsWith('rgba')&&r.samples===1&&environmentMap.count===1&&
        (!r.external||!environmentMap.first&&!environmentMap.mip&&r.layers===1),
        'Expected a single linear environment image')
    return {environmentMap,environmentSampler:'trilinear-repeat' as const}
}
