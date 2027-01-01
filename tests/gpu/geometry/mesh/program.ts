import type {} from './types.js'
import {Renderer} from '../../../../authoring/renderer.js'
import {scene,vertices,indices,cameras,type Vertex,type Template,type ObjectInstance} from '../../../../authoring/standard/index.js'
import {meshVertex} from '../../../../authoring/standard/templates.js'
import {visibility} from '../../../../authoring/standard/visibility.js'
import {visibleGroups} from '../../../../authoring/standard/mesh.js'
import {byIndex,shade,compact,assign,assigned} from 'studio/shaders'

const template:Template={
    name:'tiles',vertex:meshVertex,visibleVertex:(g,{geometry,instances,views,visible})=>
        g.bind(byIndex,{geometry,instances,views,visible},{}),
    variants:[{channels:[],shade:(g,{materials})=>g.bind(shade,{materials},{})}]
}
export function tiles(n:number,mode:'Index'|'Direct'|'Indirect'|'Task'|'TaskIndirect'|'Overflow'){
    const g=new Renderer()
    const corners:Vertex[]=[-.5,.5].flatMap(y=>[-.5,.5].map((x):Vertex=>({
        position:[x,y,.5],normal:[0,0,-1],tangent:[1,0,0,1],uv:[x+.5,y+.5]
    })))
    const geometry=vertices(g,'geometry',corners),triangles=indices(g,'triangles',[0,1,2,2,1,3],4)
    const mesh={vertices:geometry,indices:triangles,parts:[{count:6,slot:0}]}
    function coordinate(i:number){return (2*i+1)/n-1}
    const objects=Array.from({length:n*n},(_,i):ObjectInstance=>({
        mesh,objectId:i+1,palette:{0:i%3},bounds:{center:[0,0,.5],extent:[.5,.5,0]},
        current:[[1/n,0,0,coordinate(i%n)+(i%5?0:4)],[0,1/n,0,coordinate(Math.floor(i/n))],[0,0,1,0]]
    }))
    const world=scene(g,{name:'tiles',objects,materials:[1,2,3].map(i=>({template,base:[i,0,0,1] as const}))})
    const eyes=cameras(g,'views',[-1,1].map(x=>({position:[0,0,0] as const,
        projection:[[1,0,0,x*2/n],[0,1,0,0],[0,0,1,0],[0,0,0,1]] as const})))
    const batch=world.batches[0]!
    const selection=visibility()(g,'select',world,batch,eyes)!
    const {command,visible,capacity}=selection
    const view=g.image('result',{width:256,height:256,layers:2,format:'r32-uint',semantic:'data'})
    const common={name:'tiles',mask:eyes.mask,colors:[{view,clear:[0,0,0,0] as const}],
        fragment:g.bind(shade,{materials:batch.maps.materials},{})}
    if(mode==='Index')g.draw({...common,vertex:selection.vertex,vertices:6,instances:capacity,indices:triangles,indirect:command})
    else{
        const data={geometry,triangles,instances:world.instances,views:eyes.table,visible}
        const groups=[Math.ceil(capacity/8),1,1] as const
        const launch=mode==='Overflow'?{groups,indirect:g.buffer('overflow',12,[groups[0]+1,1,1])}:
            mode.endsWith('Indirect')?visibleGroups(g,'pack',selection,8):{groups}
        if(mode.startsWith('Task'))g.drawMesh({...common,...launch,
            task:g.bind(assign,{command},{}),mesh:g.bind(assigned,data,{})})
        else g.drawMesh({...common,...launch,mesh:g.bind(compact,{...data,command},{})})
    }
    return g.plan({result:{view,readback:true},command:{view:command,readback:true},visible:{view:visible,readback:true}})
}
