// One pair of plans per workload is extracted by measure.py by selecting
// the corresponding graph output, without changing the material tables.
import {Renderer,type View} from '../../../authoring/renderer.js'
import {scene,forward,vertices,indices,type Bounds,type Mesh,type ObjectInstance,type Vertex,
        type Scene} from '../../../authoring/standard/index.js'
import {visibility} from '../../../authoring/standard/visibility.js'
import {flat,lit,quad,pose,project} from './layout.js'

const g=new Renderer()
const box:Bounds={center:[.5,.5,0],extent:[.5,.5,0]}
const sphere:Bounds={center:[.5,.5,0],radius:.71}
const indexed=quad(g)
const corners:Vertex[]=[[0,0],[1,0],[0,1],[0,1],[1,0],[1,1]].map(([x,y])=>
    ({position:[x!,y!,0],normal:[0,0,-1],tangent:[1,0,0,-1],uv:[x!,y!]}))
const plain:Mesh={vertices:vertices(g,'plain',corners),parts:[{slot:1,count:6}]}
const outputs:Record<string,{view:View}>={}
// Hold the two materials, transforms, bounds, coverage and index conventions
// fixed. Increase the amount of actual geometry rather than issuing no-op work.
function detail(data:Scene,n:number):Scene{
    const grid:Vertex[]=[],list:number[]=[]
    for(let y=0;y<=n;y++)for(let x=0;x<=n;x++){
        grid.push({position:[x/n,y/n,0],normal:[0,0,-1],tangent:[1,0,0,-1],uv:[x/n,y/n]})
        if(x===n||y===n)continue
        const a=y*(n+1)+x,b=a+n+1
        list.push(a,a+1,b,b,a+1,b+1)
    }
    const batches=data.batches.map((batch,i)=>{
        const name='grid.'+n+'.'+i
        const geometry=vertices(g,name,batch.indices?grid:list.map(j=>grid[j]!))
        const index=batch.indices?indices(g,name+'.indices',list,grid.length):undefined
        return {...batch,indices:index,geometry,previousGeometry:geometry,vertices:list.length}
    })
    return {...data,batches}
}
function pair(key:string,data:Scene){
    for(const strategy of ['direct','selected'] as const){
        const name=key+'.'+strategy
        const {color}=forward(g,data,{name,width:320,height:192,
            views:[0,1].map(shift=>({projection:project(shift),position:[40,24,-500] as const})),
            lighting:{sun:[0,0,-1],radiance:[1,1,1]},select:strategy==='selected'?visibility():undefined})
        outputs[name]={view:color}
    }
}
for(const [key,total,survivors] of [['dense',1024,1024],['sparse',16384,512]] as const){
    const objects:ObjectInstance[]=[]
    for(let i=0;i<total;i++){
        const mesh=i%2?indexed:plain
        const x=i<survivors?(i%40)*1.95:-120
        const y=Math.floor(i/40)*1.8
        objects.push({objectId:i+1,mesh,bounds:i%2?box:sphere,current:pose(x,y,1.8,1.6)})
    }
    const prepared=scene(g,{name:key,objects,materials:[
        {template:flat,base:[.7,.25,.1,1]},
        {template:lit,base:[.2,.65,.4,1],roughness:.6}
    ]})
    pair(key,prepared)
    if(key==='sparse')for(const n of [2,3,4,8])pair(key+6*n*n,detail(prepared,n))
}
export default g.plan(outputs)
