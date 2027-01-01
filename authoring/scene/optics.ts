import {raster} from './raster.js'
import {pointSpreadRGB} from './programs.js'

/** Camera-local, integer offsets in output pixels. Positive y points down.
 * Each tap reads the same eye. Edge samples repeat the nearest valid pixel. */
export type LensTap=readonly [dx:number,dy:number,weight:number]
export type LensPrecision='native'|'nearestEven'

/** A normalized point-spread function on full-resolution scene-linear RGB.
 * Use its result as the capture input. The display may keep the clear input.
 * The optional conversion controls only this pass's final half-float write. */
export function pointSpread(taps:readonly LensTap[],precision:LensPrecision='native'){
    if(precision!=='native'&&precision!=='nearestEven')throw new Error('Unknown point spread precision')
    if(!Array.isArray(taps)||!taps.length||taps.length>64)throw new Error('Expected 1 to 64 lens taps')
    let total=0
    for(const tap of taps){
        if(!Array.isArray(tap)||tap.length!==3)throw new Error('Expected [x,y,weight] lens tap')
        const [x,y,w]=tap
        if(!Number.isSafeInteger(x)||!Number.isSafeInteger(y)||Math.max(Math.abs(x),Math.abs(y))>8192)
            throw new Error('Expected integer lens offsets within 8192 pixels')
        if(!Number.isFinite(w)||w<0)throw new Error('Expected a nonnegative finite lens weight')
        total+=w
    }
    if(!(total>0)||!Number.isFinite(total))throw new Error('Invalid total lens weight')
    const normalized:LensTap[]=[]
    for(const [x,y,w] of taps){
        if(!w)continue
        const amount=Math.fround(w/total)
        if(amount<2**-126)throw new Error('Lens weight below normal float range')
        normalized.push([x,y,amount])
    }
    const count=normalized.length
    while(normalized.length<64)normalized.push([0,0,0])
    return raster(pointSpreadRGB,{taps:normalized,count,nearestEven:precision==='nearestEven'})
}
