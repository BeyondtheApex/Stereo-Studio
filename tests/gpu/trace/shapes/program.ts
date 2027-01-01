import {Renderer} from '../../../../authoring/renderer.js'
import {scene,triangleScene,vertices,type Template,type Vertex} from '../../../../authoring/standard/index.js'
import {skin,project,raster,inspectSurface} from 'studio/shaders'

const template:Template={
    name:'plate',
    vertex:(g,{geometry,instances})=>g.bind(project,{geometry,instances},{}),
    variants:[{channels:[],shade:(g,{materials})=>g.bind(raster,{materials},{})}]
}
export function shapes(mode:'update'|'rebuild'|'raster',cut=false){
    const g=new Renderer()
    function quad(x:number,y:number,z:number):Vertex[]{
        return ([-1,1] as const).flatMap(b=>([-1,1] as const).map(a=>({
            position:[x*a,y*b,z] as const,normal:[0,0,-1] as const,tangent:[1,0,0,1] as const,
            uv:[(a+1)/2,(b+1)/2] as const})))
    }
    const back=quad(.3125,.59375,.75),leaf=quad(.1875,.34375,.25)
    const bindPose=vertices(g,'pose',[...back.slice(0,2),...back,...leaf])
    const joints=g.externalBuffer('joints',96)
    const geometry=g.buffer('skinned',bindPose.count)
    g.dispatch('skin',g.bind(skin,{bindPose,joints,result:geometry},{}),[1,1,1])
    // The leading sentinel is never referenced. Front and back share storage
    // but use distinct index ranges and opposite signed vertex offsets.
    const indices=g.buffer('indices',60,[99,99,99,0,1,2,2,1,3,7,8,9,9,8,10])
    const mesh={vertices:geometry,indices,parts:[{first:3,count:3,offset:2,slot:0},{first:6,count:3,offset:2,slot:1}]}
    const panel={vertices:geometry,indices,parts:[{first:9,count:cut?3:6,offset:-1,slot:2}]}
    const surface=scene(g,{name:'surface',materials:[1,2,3].map(i=>({template,base:[i,0,0,1] as const})),
        objects:[
            {mesh,objectId:7,current:[[1,0,0,-.375],[0,1,0,0],[0,0,1,0]]},
            {mesh,objectId:31,current:[[1,0,0,.375],[0,1,0,0],[0,0,1,0]],palette:{0:1,1:0}},
            {mesh:panel,objectId:91,current:[[1,0,0,.03125],[0,1,0,0],[0,0,1,0]]}
        ]})
    const extent={width:128,height:64}
    const image={...extent,format:'rgba32-float',semantic:'data'} as const
    const guide=g.image('raster',image)
    const depth=g.image('depth',{...extent,format:'depth32-float',semantic:'depth'})
    const instances=surface.instances
    const materials=surface.batches[0]!.maps.materials
    for(const [i,b] of surface.batches.entries()){
        const load=i?'load':'clear'
        const {vertices,firstVertex,indices,vertexOffset,firstInstance}=b
        g.draw({name:'draw'+i,vertex:g.bind(project,{geometry,instances},{}),
            fragment:g.bind(raster,{materials},{}),vertices,indices,vertexOffset,
            firstVertex,instances:b.instances,firstInstance,colors:[{view:guide,load,clear:[0,0,0,0]}],depth:{view:depth,load}})
    }
    const result={guide:{view:guide,readback:true}}
    if(mode==='raster')return g.plan(result)
    const {world}=triangleScene(g,'world',surface,{mode,budget:{primitives:4,updates:mode==='update'?1:undefined}})
    const hits=g.image('hits',image)
    g.dispatch('rays',g.bind(inspectSurface,{instances,materials,world,hits},{}),[16,8,1])
    return g.plan({...result,hits:{view:hits,readback:true}})
}
