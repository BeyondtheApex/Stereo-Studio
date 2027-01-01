/** Times relative to the output timestamp, in seconds. Samples are taken
 * at the centre of equal-duration bins. A custom curve is baked offline. */
import type {ShutterInput} from '../generated/wire.js'
import {checkShutterInput} from '../generated/checks.cjs'
import {checkRecord,type Input} from '../record.js'
export type Shutter=Input<ShutterInput>
export function checkShutter(s:Shutter){
    checkRecord(checkShutterInput,s,'sequence/shutter')
    if(s.closeSeconds-s.openSeconds<1e-6)throw new Error('Invalid shutter interval')
    if(Array.isArray(s.curve)&&(s.curve.length!==s.samples||!s.curve.some(x=>x>0)))
        throw new Error('Invalid shutter weights')
}
export type ResponseCurve=(phase:number,relativeSeconds:number)=>number
export function shutter<T extends Omit<Shutter,'curve'>>(settings:T,
        curve:Shutter['curve']|ResponseCurve='box'):Shutter{
    const {openSeconds,closeSeconds,samples}=settings
    checkShutter({openSeconds,closeSeconds,samples})
    const result={openSeconds,closeSeconds,samples,curve:typeof curve==='function'?
        Array.from({length:samples},(_,i)=>{
            const phase=(i+.5)/samples
            return curve(phase,openSeconds+(closeSeconds-openSeconds)*phase)
        }):curve}
    checkShutter(result)
    return result
}

/** A 180 degree shutter at 24 Hz integrates 1/48 s. */
export function rotary(hz:number,angle:number,samples:number,curve:Shutter['curve']|ResponseCurve='box',
    phase:'start'|'center'|'end'='center'):Shutter{
    if(!Number.isFinite(hz)||hz<=0||!Number.isFinite(angle)||angle<=0||angle>360||
       !['start','center','end'].includes(phase))throw new Error('Invalid rotary shutter')
    const span=angle/(360*hz)
    const openSeconds=phase==='center'?-span/2:phase==='end'?-span:0
    return shutter({openSeconds,closeSeconds:openSeconds+span,samples},curve)
}
