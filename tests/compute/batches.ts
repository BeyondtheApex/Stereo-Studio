// Padded GPU command records with a 4-byte prefix. Both the draw count
// and the command stream are produced in the submitted graph.
import * as shaders from './kernels/programs.js'
import {studio} from '../../authoring/studio.js'
import {asset,buffer,bytes,computePlan,drawArguments,elements,groups,kernel,scene,
    surfaceDraw,surfaceVertex,write} from '../../authoring/sdk.js'

const mode=asset('mode',text=>text.trim())
if(mode!=='arrays'&&mode!=='indexed')throw Error('Expected arrays or indexed')
const kind=mode==='indexed'?'drawIndexed':'draw'
const vertices=buffer('vertices',{element:surfaceVertex,kind:'vertex',capacity:9})
const indices=buffer('indices',{element:'uint',kind:'index',capacity:9})
const commands=buffer('commands',{element:'uint',kind,capacity:25})
const validated=buffer('validated',{element:'uint',kind,capacity:18})
const counts=buffer('counts',{element:'uint',kind:'count',capacity:3})
const bounded=buffer('bounded',{element:'uint',kind:'count',capacity:2})
const indirect=drawArguments(commands,validated,{maximum:3,offset:4,stride:32,
    count:{source:bytes(counts,4,4),checked:bounded}})
export default scene({...studio,history:0,compute:computePlan({
    buffers:[vertices,indices,commands,validated,counts,bounded],
    steps:[
        kernel('geometry',{grid:elements(vertices),ports:{verts:write(vertices),order:write(indices)},
            program:shaders.batchVertices}),
        kernel('commandsForFrame',{grid:groups(1),ports:{cmd:write(commands),items:write(counts)},params:{draws:3,bad:9},
            program:shaders.batchCommands})
    ],
    draws:[surfaceDraw('objects',vertices,{indices:mode==='indexed'?indices:undefined,indirect})],
})})
