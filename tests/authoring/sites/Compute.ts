import {compute,computePlan,groups,kernel} from '../../../authoring/sdk.js'

const launch=kernel('diagnostic',{
    program:{file:'studio:tests/compute/kernels/advance.slang',entry:'absentEntry'},
    grid:groups(1),ports:{}
})
export default compute(computePlan({steps:[launch]}))
