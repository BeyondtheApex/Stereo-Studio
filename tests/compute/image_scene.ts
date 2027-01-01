// Make the existing stereo triangle depend on persistent texture storage.
// The SSBO is deliberately transient. Neither eye can advance the counter.
import * as shaders from './kernels/programs.js'
import triangle from './geometry.js'
import {computePlan,image,kernel,groups,update,write} from '../../authoring/sdk.js'

const original=triangle.compute!
const tick={...original.buffers.find(b=>b.name==='tick')!,words:undefined,life:'transient'} as const
const age=image('age',{format:'r32-uint',width:1,height:1,life:'persistent',words:[0]})
const prefix=computePlan({buffers:[tick],images:[age],steps:[
    kernel('clockImage',{grid:groups(1),ports:{historyTex:update(age),counter:write(tick)},
        program:shaders.clockImage})
]})
export default {...triangle,compute:{...original,images:prefix.images,
    buffers:original.buffers.map(b=>b.name===tick.name?tick:b),steps:[...prefix.steps,...original.steps]}}
