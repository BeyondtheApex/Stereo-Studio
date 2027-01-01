import type {RenderGraph,Handle} from './graph.js'
import {raster,type Contracts} from './raster.js'
import {estimatePupil,blurCircle,gatherHaze,spreadMist,resolveLens} from './programs.js'

/** A circular pupil in front of a rectilinear stereo camera. Keep these
 * physical dimensions consistent with the synthetic camera's EXIF values.
 * The renderer supplies the current projection, focus in metres and Z. */
export interface Objective {
    readonly focalLengthMm:number
    readonly fNumber:number
    /** Maximum defocus radius as a fraction of output height. */
    readonly maxRadius?:number
    /** Fraction of linear light redistributed through a broad Gaussian. */
    readonly scatter?:number
    /** Gaussian sigma as a fraction of output height. */
    readonly scatterWidth?:number
    /** Approximate the circular pupil's diffraction MTF near Nyquist. */
    readonly diffraction?:boolean
}

function range(value:number,min:number,max:number,name:string){
    if(!Number.isFinite(value)||value<min||value>max)throw new Error('Invalid objective '+name)
    return value
}

/** Returns reusable typed raster functions. The single-surface depth source
 * can reject leaks but cannot reveal occluded colour behind a silhouette. */
export function lensFilters(lens:Objective){
    const diameter=.001*range(lens.focalLengthMm,1,600,'focal length')/range(lens.fNumber,.5,64,'f-number')
    const maxRadius=range(lens.maxRadius??.022,0,.06,'blur limit')
    const scatter=range(lens.scatter??.04,0,.25,'scatter')
    const width=range(lens.scatterWidth??.018,.001,.055,'scatter width')
    if(lens.diffraction!==undefined&&typeof lens.diffraction!=='boolean')throw new Error('Invalid objective diffraction flag')
    const halfDiameter=diameter*.5
    const spacing=width*.375
    return {
        pupil:raster(estimatePupil,{halfDiameter,maxRadius},2),
        circle:raster(blurCircle,{},2),
        haze:raster(gatherHaze,{},4),
        widen:raster(spreadMist,{horizontal:true,spacing},4),
        diffuse:raster(spreadMist,{horizontal:false,spacing},4),
        resolveLens:raster(resolveLens,{halfDiameter,maxRadius,
            diffraction:lens.diffraction!==false,diffractionScale:.5e-9/diameter,scatter})
    }
}

/** Use the returned full-resolution linear signal for display, capture or
 * both. Set the built-in style.blur and style.glow to zero to avoid stacking. */
export function throughLens(g:RenderGraph,source:Handle<'surface'>,
        f:Contracts<ReturnType<typeof lensFilters>>,id='objective'){
    const pupil=g.filter(id+'.pupil',f.pupil,source)
    const disc=g.filter(id+'.circle',f.circle,pupil)
    const low=g.filter(id+'.haze',f.haze,source)
    const streak=g.filter(id+'.wide',f.widen,low)
    const glare=g.filter(id+'.diffuse',f.diffuse,streak)
    return g.filter(id+'.resolve',f.resolveLens,source,disc,glare)
}
