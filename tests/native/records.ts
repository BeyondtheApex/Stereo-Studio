// Exercise the existing startup workload and its two-eyes geometry probe.
// Two kernels consume the same versioned inputs. Never expose an ECS pointer to Slang.
import * as shaders from './kernels/programs.js'
import base from '../runtime/startup.js'
import {buffer,computePlan,elements,groups,kernel,read,resourceInput,scene,surfaceDraw,
    surfaceVertex,write} from '../../authoring/sdk.js'

const totals=resourceInput({source:'meters.total',format:'totals.u32x4'})
const count=buffer('counts',{element:'uint',capacity:1})
const mesh=buffer('vertices',{element:surfaceVertex,capacity:3,kind:'vertex'})
export function records(mixed=false,program=base){
    const bias=resourceInput({source:'meters.bias',format:'totals.u32x4'})
    const items=mixed?{items:totals,bias}:{items:totals}
    return scene({...program,history:0,compute:computePlan({
        buffers:[count,mesh],
        steps:[
            kernel('sample',{grid:groups(1),ports:{...items,counts:write(count)},
                program:mixed?shaders.sampleMixed:shaders.sample}),
            kernel('form',{grid:elements(mesh),ports:{...items,counts:read(count),verts:write(mesh)},
                program:mixed?shaders.formMixed:shaders.form})
        ],
        draws:[surfaceDraw('published',mesh)]
    })})
}
export default records()
