import {Renderer,type View} from '../../../authoring/renderer.js'
import {scene,forward,vertices,type Bounds,type Mesh,type ObjectInstance,type Projection,
        type Targets,type Vertex} from '../../../authoring/standard/index.js'
import {visibility} from '../../../authoring/standard/visibility.js'
import {flat,shifted,pose,project,quad,width,height} from './layout.js'

const g=new Renderer()
const box:Bounds={center:[.5,.5,0],extent:[.5,.5,0]}
const sphere:Bounds={center:[.5,.5,0],radius:.71}
const indexed=quad(g)
const corners:Vertex[]=[[0,0],[1,0],[0,1],[0,1],[1,0],[1,1]].map(([x,y])=>
    ({position:[x!,y!,0],normal:[0,0,-1],tangent:[1,0,0,-1],uv:[x!,y!]}))
const plain:Mesh={vertices:vertices(g,'plain',[...corners,...corners]),parts:[{slot:1,first:6,count:6}]}
const objects:ObjectInstance[]=[]
const positions=new Map([[0,-6],[1,76],[63,12],[64,24],[128,36],[129,48]])
for(let i=0;i<133;i++)objects.push({objectId:100+i,mesh:indexed,bounds:box,
    current:pose(positions.get(i)??-128,4,4,4)})
for(let i=0;i<65;i++)objects.push({objectId:300+i,mesh:plain,bounds:sphere,
    current:pose(2+i%13*5,12+Math.floor(i/13)*6,4,4,.25)})
objects.push({objectId:500,mesh:quad(g,'split',true),bounds:box,current:pose(56,42,-16,4)})
// Same topology and texture but independent alpha layers, near one given first.
for(const [index,z] of [[3,.25],[2,.5]] as const)objects.push({
    objectId:600+index,mesh:indexed,bounds:box,current:pose(20,42,8,4,z),distance:z,palette:{0:index}
})
const prepared=scene(g,{name:'objects',objects,materials:[
    {template:flat,base:[1,0,0,1]},{template:flat,base:[0,1,0,1]},
    {template:flat,base:[0,1,0,.5],mode:'alpha'},{template:flat,base:[0,0,1,.5],mode:'alpha'}
]})
const view=(projection:Projection)=>({projection,position:[40,24,-500] as const})
const base={width,height,views:[view(project()),view(project(8))],channels:['id'],prepass:true,
    lighting:{sun:[0,0,-1],radiance:[1,1,1]}} as const
const normal={...base,lighting:{...base.lighting,shadow:{projection:project(-20),width,height}}}
function reject(message:string,test:()=>unknown){
    try{test()}catch(e){if(String(e).includes(message))return;throw e}
    throw Error('Accepted invalid visibility setup '+message)
}
function bad(template=flat,bounds?:Bounds,limits?:{active?:number;capacity?:number}){
    const graph=new Renderer()
    const data=scene(graph,{name:'negative',objects:[{objectId:1,mesh:quad(graph),bounds}],
        materials:[{template}]})
    return forward(graph,data,{...base,name:'test',select:visibility(()=>limits??{})})
}
reject('requires object bounds',()=>bad())
reject('Missing visible vertex variant',()=>bad(shifted,box))
reject('Negative bound size',()=>bad(flat,{center:[0,0,0],radius:-1}))
reject('Invalid visibility budget',()=>bad(flat,sphere,{capacity:0}))
reject('Invalid visibility budget',()=>bad(flat,sphere,{active:2}))
reject('does not fit in one group',()=>{
    const graph=new Renderer()
    const mesh=quad(graph)
    const data=scene(graph,{name:'limit',materials:[{template:flat}],objects:Array.from({length:513},(_,i)=>
        ({objectId:i+1,mesh,bounds:box}))})
    forward(graph,data,{...base,name:'limit',select:visibility(()=>({singleGroup:true}))})
})
// @ts-expect-error A bound cannot identify both a sphere and a box.
reject('Expected one bounding shape',()=>bad(flat,{center:[0,0,0],radius:1,extent:[1,1,1]}))
const outputs:Record<string,{view:View;readback:boolean}>={}
function output(name:string,s:View|undefined){
    if(!s)throw Error('Missing output '+name)
    outputs[name]={view:s,readback:true}
}
function images(name:string,t:Targets){
    output(name+'.id',t.id)
    output(name+'.color',t.color)
    output(name+'.depth',t.depth)
    output(name+'.shadow',t.shadow)
}
function report(name:string,t:Targets,all=false){
    if(!t.selections?.length)throw Error('Missing GPU selection')
    for(const [i,s] of t.selections.entries()){
        if(!all&&i)break
        for(const k of ['visible','command','status','masks'] as const)output(name+'.'+i+'.'+k,s[k])
    }
}
images('reference',forward(g,prepared,{...normal,name:'reference'}))
const selected=forward(g,prepared,{...normal,name:'selected',select:visibility(()=>({singleGroup:false}))})
if(selected.selections?.length!==9)throw Error('Prepass duplicated visibility or shadow drew transparent materials')
images('selected',selected)
report('lists',selected,true)
const mixed=forward(g,prepared,{...normal,name:'mixed',select:visibility(b=>b.instances===1?false:{})})
if(mixed.selections?.length!==5)throw Error('Expected direct and compacted batches')
images('mixed',mixed)
report('local',mixed,true)
const zero=forward(g,prepared,{...base,name:'zero',select:visibility(()=>({active:0}))})
report('zero',zero)
output('zero.color',zero.color)
const limited=forward(g,prepared,{...base,name:'overflow',select:visibility(b=>({capacity:b.firstInstance?b.instances:5}))})
report('overflow',limited)
output('overflow.id',limited.id)
const broken=forward(g,prepared,{...base,name:'badPlane',views:[view([[0,0,0,0],[0,0,0,0],[0,0,0,0],[0,0,0,0]])],
    select:visibility()})
report('badPlane',broken)
const corrupt=scene(g,{name:'corrupt',objects:[objects[0]!],materials:[{template:flat}],
    supplyBounds:(name,t)=>g.buffer(name,t.words.length*4,[0x7fc00000,...t.words.slice(1)])})
report('badBound',forward(g,corrupt,{...base,name:'badBound',select:visibility()}))
export default g.plan(outputs)
