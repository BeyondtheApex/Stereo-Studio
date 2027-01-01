// Extend the existing physics test without changing its physics, camera,
// algorithm, indirect dispatch, vertex format or shading.
import * as shaders from './kernels/programs.js'
import base,{views} from './physical.js'
import {asset,buffer,computePlan,drawArguments,elements,groups,kernel,read,surfaceDraw,visibility,viewInput,viewPlanes,write}
    from '../../authoring/sdk.js'

if(false){
    const rig={name:'head',views:[{name:'left'},{name:'right'}]} as const
    const left=viewInput(rig,'left')
    // @ts-expect-error A literal rig rejects unknown view names.
    viewInput(rig,'center')
    // @ts-expect-error A camera port cannot be used as a write target.
    kernel('bad',{grid:groups(1),ports:{eye:{...left,access:'write'}},program:{file:'typecheck.slang'}})
    // @ts-expect-error One port cannot refer to a camera and an image.
    kernel('bad',{grid:groups(1),ports:{eye:{...left,image:{resource:'raw',mip:0,firstLayer:0,layers:1}}},program:{file:'typecheck.slang'}})
}
const original=base.compute!
const mesh=original.buffers.find(b=>b.name==='vertices')!
const source=original.buffers.find(b=>b.name==='issued')!
const count=mesh.capacity/3
const capacity=asset('visibleCapacity',Number)
const spheres=buffer('bounds',{element:'float4',capacity:count})
const cameras=views&&viewPlanes('selectViews',views.map(([pipeline,view])=>viewInput(pipeline,view)))
const planes=cameras?.planes??buffer('planes',{element:'float4',capacity:12})
const cull=visibility('compact',{spheres,planes,capacity,vertices:3})
const commands=buffer('stream',{element:'uint',kind:'draw',capacity:4*capacity})
const checked=buffer('safeStream',{element:'uint',kind:'draw',capacity:6*capacity})
const active=buffer('drawCount',{element:'uint',kind:'count',capacity:1})
const bounded=buffer('boundedCount',{element:'uint',kind:'count',capacity:2})
const resources=[spheres,planes,...cull.buffers,commands,checked,active,bounded]
const draw=drawArguments(commands,checked,{maximum:capacity,count:{source:active,checked:bounded}})
const plan=computePlan({
    buffers:[mesh,source,...resources],
    steps:[
        cameras?.step??kernel('selectViews',{grid:groups(1),ports:{frusta:write(planes)},
            program:shaders.fixedFrusta}),
        kernel('makeBounds',{grid:elements(spheres),ports:{verts:read(mesh),countIn:read(source),
            boundsOut:write(spheres)},
            program:cameras?shaders.dynamicBounds:shaders.bounds}),
        cull.step,
        kernel('pack',{grid:groups(Math.ceil(capacity/64)),params:{limit:capacity,padded:0},ports:{
            compacted:read(cull.visible),info:read(cull.command),cmd:write(commands),items:write(active)},
            program:shaders.pack})
    ],
    draws:[surfaceDraw('points',mesh,{indirect:draw})],
})
export default {...base,compute:{...plan,buffers:[...original.buffers.filter(b=>b.name!=='checked'),...resources],
    steps:[...original.steps,...plan.steps]}}
