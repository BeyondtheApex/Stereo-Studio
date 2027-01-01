// The first two stages share no shader ABI with a camera or graphics pass.
// This is an engineering regression for packing, typed bindings and tail groups.
import * as shaders from './kernels/programs.js'
import {buffer,bytes,compute,computePlan,copy,elements,fill,groups,kernel,read,readback,update,write}
    from '../../authoring/sdk.js'

const length=131,capacity=160
const src=buffer('points',{element:{xy:'float2',index:'uint'},capacity:length,life:'static',
    initial:Array.from({length},(_,i)=>({xy:[i+.5,i*2] as const,index:i+3}))})
const scratch=buffer('work',{element:'uint',capacity,length})
const result=buffer('result',{element:'uint',capacity,kind:'bytes'})
const flags=buffer('flags',{element:'uint',capacity:1,kind:'count',life:'persistent',initial:[0]})
export default compute(computePlan({
    buffers:[src,scratch,result,flags],
    steps:[
        fill('clear',scratch,0xcafe1234),
        kernel('transform',{grid:elements(src),ports:{points:read(src),work:write(scratch)},params:{bias:7},
            program:shaders.points}),
        copy('publish',scratch,result),
        kernel('advance',{grid:groups(1),ports:{state:update(flags),raw:update(result)},
            program:shaders.advance}),
    ],
    readbacks:[readback('values',result),readback('last',bytes(scratch,(length-1)*4,4)),readback('ticks',flags)]
}))
