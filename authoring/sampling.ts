import {temporalKernel,sources} from './compute.js'
import type {TemporalKernel} from './generated/wire.js'
import {interpolate} from './kernels/programs.js'

// Common producer set. A project can supply its own temporalKernel with
// a different module or a subset of these streams, without inline source.
export function samplePhysics(options:{name?:string;threads?:number}={}):TemporalKernel {
    const {threads=interpolate.threads.x,name='samplePhysics'}=options
    if(!Number.isInteger(threads)||threads<1||threads>1024)throw Error('Invalid sampling workgroup')
    return temporalKernel({name,program:{...interpolate,threads:{...interpolate.threads,x:threads},
        defines:{SAMPLE_WIDTH:threads}},
        streams:{rigid:sources.rigid,deformable:sources.deformable,fluid:sources.fluid}})
}
