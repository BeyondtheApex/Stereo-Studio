import {resourceInput,sources} from './compute.js'
import {transformBytes} from './solver.js'

// Application-side source selection. The runtime graph receives an ordinary
// read-only publication and patches its authenticated row count at binding.
type SolverChannel='rigid'|'deformable'|'fluid'
type SolverSample='presented'|'current'|'previousOrCurrent'
export function solverInput(channel:SolverChannel,sample:SolverSample='presented'){
    if(!['rigid','deformable','fluid'].includes(channel)||
       !['current','presented','previousOrCurrent'].includes(sample))throw Error('Unknown solver input')
    const endpoint=sources[channel]
    return resourceInput({source:endpoint.source+(sample==='current'?'':'.'+sample),format:endpoint.format,
        stride:channel==='rigid'?transformBytes:16})
}
