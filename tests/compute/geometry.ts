// The default studio workload supplies the entire camera, lighting and
// multiview graph. This triangle exists only to detect missed GPU writes,
// failed guards and repeated state advancement during priming or per eye.
import * as shaders from './kernels/programs.js'
import {studio} from '../../authoring/studio.js'
import {buffer,computePlan,drawArguments,elements,groups,kernel,read,scene,surfaceDraw,
    surfaceVertex,update,write} from '../../authoring/sdk.js'

const tick=buffer('tick',{element:'uint',capacity:1,initial:[0],life:'persistent',kind:'count'})
const mesh=buffer('mesh',{element:surfaceVertex,capacity:3,kind:'vertex'})
const indices=buffer('order',{element:'uint',kind:'index',capacity:3})
const issued=buffer('issued',{element:'uint',kind:'drawIndexed',capacity:6})
const safe=buffer('safe',{element:'uint',kind:'drawIndexed',capacity:6})
export default scene({...studio,history:0,compute:computePlan({
    buffers:[tick,mesh,indices,issued,safe],
    steps:[
        kernel('command',{grid:groups(1),ports:{counter:update(tick),commands:write(issued)},params:{fixedTick:0,amount:3},
            program:shaders.geometryCommand}),
        kernel('form',{grid:elements(mesh),params:{lastIndex:2},ports:{counter:read(tick),verts:write(mesh),tri:write(indices)},
            program:shaders.geometryForm}),
    ],
    draws:[surfaceDraw('probe',mesh,{indices,indirect:drawArguments(issued,safe,4)})],
})})
