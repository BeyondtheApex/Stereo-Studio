import {asset,buffer,compute,computePlan,elements,kernel,readback,write} from '../../authoring/sdk.js'

const capacity=asset('capacity',Number)
const dst=buffer('output',{element:'uint',capacity})
export default compute(computePlan({
    buffers:[dst],
    steps:[kernel('procedural',{grid:elements(dst),ports:{dst:write(dst)},
        program:{file:'asset:kernel',entry:'buildArray'}})],
    readbacks:[readback('values',dst)],
}))
