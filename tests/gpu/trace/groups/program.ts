import {Renderer} from '../../../../authoring/renderer.js'
import {float,rgba8,vertices,scene,triangleGeometry,type Template,type Vertex} from '../../../../authoring/standard/index.js'
import {leafVertex,leafFragment,light,sky,trim,tint,leafHit,leafInline,sphere,sphereHit,sphereInline} from 'studio/shaders'

const template:Template={
    name:'leaf',
    vertex:(g,{geometry})=>g.bind(leafVertex,{geometry},{}),
    variants:[{channels:[],shade:(g,{materials,baseMap})=>g.bind(leafFragment,{materials,alphaMap:baseMap},{})}]
}
export function garden(mode:'raster'|'callable'|'inline'){
    const g=new Renderer()
    const shape={width:96,height:48,format:'rgba32-float',semantic:'data'} as const
    const data:Vertex[]=[]
    for(const [x,y] of [[0,0],[1,0],[0,1],[0,1],[1,0],[1,1]] as const)
        data.push({position:[-.875+x*.75,-.75+y*1.5,.5],normal:[0,0,-1],tangent:[1,0,0,1],uv:[x,y]})
    const geometry=vertices(g,'leaves',data)
    const alpha=rgba8(g,'alpha',4,4,Array.from({length:16},(_,i)=>(i+Math.floor(i/4))%2?0xffffffff:0x00ffffff),'linear')
    const plant=scene(g,{name:'plant',objects:[{objectId:7,mesh:{vertices:geometry,parts:[{slot:0,count:6}]}}],
        materials:[{template,mode:'clip',cutoff:.5,base:[.5,.5,.5,1],baseMap:alpha}]})
    const {materials,baseMap:alphaMap}=plant.batches[0]!.maps
    const guide=g.image('guide',shape)
    g.draw({name:'raster',vertex:g.bind(leafVertex,{geometry},{}),vertices:6,
        fragment:g.bind(leafFragment,{materials,alphaMap},{}),colors:[{view:guide,clear:[0,0,0,0]}]})
    const result={guide:{view:guide,readback:true}}
    if(mode==='raster')return g.plan(result)
    const {meshes,placements,instances}=triangleGeometry(g,'leaf',plant,{mask:()=>1})
    const bounds=g.buffer('bounds',32,[0,0,.25,-.25,.25,.75,.25,.75].map(float))
    const world=g.acceleration('world',[...meshes,{kind:'aabbs',count:1,stride:24,bounds:g.slice(bounds,8,24)}],
        {mode:'fixed',instances:[...placements,{id:51,mesh:1,mask:2,record:1}],budget:{primitives:3}})
    const output=g.image('hits',shape)
    const inline=mode==='inline'
    g.trace('light',{generation:g.bind(light,{world,output},{}),misses:[g.bind(sky,{},{})],
        hits:[
            {closest:g.bind(inline?leafInline:leafHit,{materials,instances},{}),any:g.bind(trim,{materials,alphaMap},{})},
            {closest:g.bind(inline?sphereInline:sphereHit,{world},{}),intersection:g.bind(sphere,{},{})}
        ],
        callables:inline?[]:[g.bind(tint,{},{})],recursion:2,
        budget:{payloadBytes:16,attributeBytes:8,callableBytes:16,stackBytes:65536,tableBytes:1024}
    },[shape.width,shape.height,1])
    return g.plan({...result,hits:{view:output,readback:true}})
}
