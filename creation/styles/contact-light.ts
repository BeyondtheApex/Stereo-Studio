import {horizonAO,cleanAO,applyAO} from './programs.js'
import {type Handle,type RenderGraph,type Slot,raster,type Contracts} from '../../authoring/sdk.js'

type Scalar=number|Slot<number>
export type OcclusionOptions={
    /** Distance in metres. The pixel footprint follows the current eye's projection. */
    radius:Scalar
    /** Zero leaves the source unchanged. A typical starting value is one. */
    strength:Scalar
    quality?:'draft'|'balanced'|'fine'
}

/** Short-range ambient visibility. Estimate one horizon per direction, then
 * use local depth and tilt to avoid smearing silhouettes during reconstruction.
 * Fixed spatial phases keep the result independent of display and shutter rate. */
export function contactLight({radius,strength,quality='balanced'}:OcclusionOptions){
    const [axes,taps]=quality==='fine'?[6,5]:quality==='draft'?[3,3]:[4,4]
    return {
        horizon:raster(horizonAO,{radius,axes,taps},2),
        clean:raster(cleanAO,{},2),
        shade:raster(applyAO,{strength})
    }
}

export function contactShadows(g:RenderGraph,source:Handle<'surface'>,
        f:Contracts<ReturnType<typeof contactLight>>,id='indirect'){
    const raw=g.filter(id+'.visibility',f.horizon,source)
    const smooth=g.filter(id+'.denoise',f.clean,raw)
    return g.filter(id+'.shade',f.shade,source,smooth)
}
