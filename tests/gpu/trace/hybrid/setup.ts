import {Renderer} from '../../../../authoring/renderer.js'
import {cameras,clipSpace,scene,vertices,type Template,type Vertex} from '../../../../authoring/standard/index.js'
import {projectSurface,guideSurface} from 'studio/shaders'

const template:Template={
    name:'guide',
    vertex:(g,{geometry,views,instances})=>g.bind(projectSurface,{geometry,views,instances},{}),
    variants:[{channels:[],shade:(g,{materials})=>g.bind(guideSurface,{materials},{})}]
}
export function setup(split=true){
    const g=new Renderer()
    const image={width:32,height:16,format:'rgba32-float',semantic:'linear'} as const
    const data:Vertex[]=[]
    for(const [x,y] of [[-1,-1],[1,-1],[-1,1],[-1,1],[1,-1],[1,1]] as const){
        data.push({position:[x/2,y/2,.5],normal:[0,0,-1],tangent:[1,0,0,1],uv:[(x+1)/2,(y+1)/2]})
    }
    // Leave a sentinel triangle outside the selected mesh range.
    const sentinel:Vertex={...data[0]!,position:[0,0,0],normal:[0,0,1]}
    const geometry=vertices(g,'vertices',[sentinel,sentinel,sentinel,...data])
    const mesh={vertices:geometry,parts:[{slot:0,first:3,count:data.length}]}
    const views=cameras(g,'camera',[{projection:clipSpace,position:[0,0,0]}],
        (name,r)=>g.externalBuffer(name,r.words.length*4)).table
    const surface=scene(g,{name:'surface',materials:[
        {template,base:[.5,.25,.125,1],emission:[.03125,0,0]},
        {template,base:[.5,.125,.5,1],emission:[.03125,0,0]}
    ],objects:[
        {mesh,objectId:911,current:[[.5,0,0,.25],[0,1,0,0],[0,0,1,0]],palette:{0:split?1:0}},
        {mesh,objectId:37,current:[[.5,0,0,-.25],[0,1,0,0],[0,0,1,0]]}
    ]})
    const batch=surface.batches[0]!
    const {maps:{materials},vertices:count,instances,firstVertex}=batch
    const guide=g.image('guide',image)
    g.draw({name:'raster',vertex:template.vertex(g,{geometry,views,instances:surface.instances,previousGeometry:geometry}),
        fragment:g.bind(guideSurface,{materials},{}),vertices:count,instances,firstVertex,
        colors:[{view:guide,clear:[0,0,0,0]}]})
    return {g,image,surface,views,guide,materials}
}

export function raster(split:boolean){
    const {g,guide}=setup(split)
    return g.plan({image:{view:guide,readback:true}})
}
