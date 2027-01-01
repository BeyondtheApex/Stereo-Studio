// The producer advances entirely on-device. The second word of a 5-word
// allocation intentionally exercises a 4-byte offset on the next dispatch.
import * as shaders from './kernels/programs.js'
import {buffer,bytes,compute,computePlan,fill,groups,indirect,kernel,readback,update,write}
    from '../../authoring/sdk.js'

const counter=buffer('counter',{element:'uint',kind:'count',life:'persistent',capacity:1,initial:[0]})
const args=buffer('arguments',{element:'uint',kind:'dispatch',capacity:5})
const gate=buffer('gate',{element:'uint',kind:'dispatch',capacity:4})
const values=buffer('values',{element:'uint',capacity:192})
export default compute(computePlan({
    buffers:[counter,args,gate,values],
    steps:[
        fill('clear',values,0xcdcdcdcd),
        fill('reset',args,0xdeadbeef),
        kernel('generate',{grid:groups(1),ports:{lengths:update(counter),commands:update(args)},
            program:shaders.issueJobs}),
        kernel('consume',{ports:{jobs:write(values)},grid:indirect(args,{offset:4,checked:gate,maxGroups:3}),
            program:shaders.markJobs})
    ],
    // Only the validation status and consumer output leave the device.
    readbacks:[readback('values',values),readback('status',bytes(gate,12,4))],
}))
