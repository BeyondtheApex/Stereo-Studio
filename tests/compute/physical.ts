// The existing studio camera and lighting let this fixture compare GPU
// publication -> indirect compute -> indirect graphics against a CPU mesh.
// None of the kernels receive the number of active bodies from the host.
import * as shaders from './kernels/programs.js'
import {asset,buffer,computePlan,drawArguments,fill,floatWord,groups,indirect,kernel,keyframes,
        resourceInput,solverInput,sources,scene,surfaceDraw,surfaceVertex,write,type OutputPlan,
        box,dynamic,paint,world} from '../../authoring/sdk.js'
import {studio} from '../../authoring/studio.js'

type Settings={rows:number;capacity:number;channel?:'rigid'|'deformable'|'fluid';published?:boolean;sample:'current'|'previousOrCurrent'|'presented'
    outputs?:OutputPlan;views?:readonly [string,string][]}
const settings=asset('settings',text=>JSON.parse(text) as Settings)
const {rows,capacity,sample,outputs,channel='rigid'}=settings
export const views=settings.views
// Sweep both eyes without editing the control workload. The unculled and
// compact variants use the same track and the same sample times.
const motion=views?keyframes('camera.yaw',[
    {t:0,value:-.13},{t:.12,value:.14},{t:.9,value:-.53},
    {t:1.7,value:.41},{t:2.9,value:-.46},{t:4,value:.31},{t:8,value:-.13}
]).tracks:undefined
const physical:Record<string,ReturnType<typeof dynamic>>={}
const material=paint([.05,.1,.2],.4)
for(let i=0;i<rows;i++){
    // Binary fractions permit an exact reference from positions and sizes.
    const x=((i+16)%32-16)/32-.125,y=1.5-Math.floor(i/32)/64
    physical['object'+i]=dynamic(box([x,y,.625],[.007,.007,.007],material),.01,false)
}
if(false){
    // @ts-expect-error Physical publications can only be read.
    kernel('bad',{grid:groups(1),ports:{p:{...solverInput('rigid'),access:'write'}},program:{file:'typecheck.slang'}})
    // @ts-expect-error Domain-specific payloads cannot reach the compute contract.
    kernel('retired',{grid:groups(1),ports:{p:{access:'read',physics:{channel:'rigid',sample:'current'}}},program:{file:'typecheck.slang'}})
    // @ts-expect-error Every port must have exactly one source.
    kernel('absent',{grid:groups(1),ports:{p:{access:'read'}},program:{file:'typecheck.slang'}})
    // @ts-expect-error A producer is a typed channel, never a native handle.
    solverInput(42)
}
// Keep a producer with zero custom rows. Positive cases have no legacy
// interaction or host target and run directly on the device.
const stage=rows?world({objects:physical}):
    world({objects:physical,physics:{prop:{at:[-.75,.8,.1],radius:.04,color:[.3,.1,.2]}}})
// Optional engineering check. Both consumers must see the same imported
// descriptor, even when the graphic input is a different presented sample.
const extra=settings.published?{
    palette:resourceInput(sources.skinPalette),morphs:resourceInput(sources.morphWeights),
    records:resourceInput(sources[channel])
}:{}
const points=solverInput(channel,sample),current=solverInput(channel,'current')
const grid=buffer('grid',{element:'uint',kind:'dispatch',capacity:3})
const bounded=buffer('bounded',{element:'uint',kind:'dispatch',capacity:4})
const issued=buffer('issued',{element:'uint',kind:'draw',capacity:4})
const checked=buffer('checked',{element:'uint',kind:'draw',capacity:6})
const vertices=buffer('vertices',{element:surfaceVertex,kind:'vertex',capacity:3*capacity})
export default scene({...studio,world:stage,on:[],history:0,...(outputs?{outputs}:{}),
    ...(motion?{tracks:motion}:{}),compute:computePlan({
    buffers:[grid,bounded,issued,checked,vertices],
    steps:[
        fill('initialize',vertices),
        kernel('prepare',{grid:groups(1),ports:{points,current,...extra,dispatchArgs:write(grid),command:write(issued)},
            program:settings.published?shaders.preparePublished:shaders.prepare}),
        kernel('generate',{grid:indirect(grid,{checked:bounded,maxGroups:Math.ceil(capacity/64)}),
            ports:{points,verts:write(vertices)},params:{capacity,radius:floatWord(capacity<=4 ? .125 : 1/128)},
            program:shaders.generate})
    ],
    draws:[surfaceDraw('points',vertices,{indirect:drawArguments(issued,checked)})],
})})
