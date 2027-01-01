// Two full GPU writes and a read. The final element always lies in a partial group.
import * as shaders from './kernels/programs.js'
import {asset,buffer,compute,computePlan,elements,kernel,read,readback,write} from '../../authoring/sdk.js'

const capacity=asset('capacity',Number)
const src=buffer('input',{element:'uint',capacity})
const result=buffer('result',{element:'uint',capacity})
export default compute(computePlan({
    buffers:[src,result],
    steps:[
        kernel('seed',{grid:elements(src),ports:{dst:write(src)},
            program:shaders.seed}),
        kernel('transform',{grid:elements(result),ports:{src:read(src),dst:write(result)},
            program:shaders.transform}),
    ],
    readbacks:[readback('values',result)],
}))
