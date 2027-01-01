import {Renderer} from '../../../../authoring/renderer.js'
import {scene,forward,clipSpace,indices,rgba8,vertices,triangleScene,type Camera,type Buffer,type ObjectInstance,type Vertex} from '../../../../authoring/standard/index.js'
import {unlit} from '../../../../authoring/standard/templates.js'
import {inlinePick,pickSurface,maskSurface,found,absent} from 'studio/shaders'

export function mask(mode:'raster'|'query'|'trace',positions:readonly number[]=[-2,2]){
    const g=new Renderer(),width=128,height=64
    const corners:Vertex[]=[-1,1].flatMap(y=>[-1,1].map((x):Vertex=>({
        position:[x,y,0],normal:[0,0,-1],tangent:[1,0,0,1],uv:[(x+1)/2,(y+1)/2]
    })))
    const points=vertices(g,'points',corners)
    // Imported geometry includes a prefix and a nonzero signed vertex base.
    // The shader reads the range actually selected by the first BLAS.
    const elements=indices(g,'elements',[0,0,0,1,2,3,3,2,4],5)
    const mesh={vertices:points,indices:elements,parts:[{slot:0,first:3,count:6,offset:-1}]}
    const mask=rgba8(g,'alpha',4,4,Array.from({length:16},(_,i)=>{
        const opacity=[0,64,128,255][(i+Math.floor(i/4))%4]!
        return 0x804020+opacity*0x1000000
    }),'srgb')
    const panels=Array.from({length:4},(_,i):ObjectInstance=>({
        objectId:11+i,mesh,palette:{0:i%2},tint:[1,1,1,i<2?1:.5],
        current:[[.21875,0,0,-.75+i/2],[0,.5,0,0],[0,0,1,.25]]
    }))
    const worldData=scene(g,{name:'panels',objects:[...panels,
        {objectId:45,mesh,palette:{0:2},current:[[.5,0,0,-.5],[0,.75,0,0],[0,0,1,.75]]}],
        materials:[
            {template:unlit,mode:'clip',base:[1,1,1,1],baseMap:mask,cutoff:.5},
            {template:unlit,mode:'clip',base:[1,1,1,.5],baseMap:mask,cutoff:.25},
            {template:unlit,base:[.25,.5,.125,1]}
        ]})
    let views:Buffer|undefined
    const out=forward(g,worldData,{name:'raster',width,height,channels:['id'],prepass:true,
        views:positions.map((shift):Camera=>({position:[0,0,0],
            projection:[[1,0,0,shift*2/width],clipSpace[1],clipSpace[2],clipSpace[3]]})),
        supplyViews(name,{words}){
            const b=g.buffer(name,4*words.length,words)
            if(name==='raster.views')views=b
            return b
        },
        lighting:{sun:[0,0,-1],radiance:[1,1,1],ambient:[1,1,1],shadow:{projection:clipSpace,width,height}}
    })
    if(!views||!out.shadow||!out.id)throw Error('Incomplete raster reference')
    const result={id:{view:out.id,readback:true},depth:{view:out.depth,readback:true},
        shadow:{view:out.shadow,readback:true},color:{view:out.color,readback:true}}
    if(mode==='raster')return g.plan(result)
    const {world,meshes,instances}=triangleScene(g,'panels.world',worldData,{mode:'fixed',budget:{primitives:4}})
    const [cut,solid]=meshes
    if(!cut?.indices||cut.opaque||!solid?.opaque)throw Error('Expected a masked mesh and an opaque mesh')
    const {materials,baseMap,materialSampler}=worldData.batches[0]!.maps
    const data={geometry:cut.positions,triangles:cut.indices,instances,materials,baseMap,materialSampler}
    const layers=positions.length
    const hits=g.image('hits',{width,height,layers,format:'r32-uint',semantic:'data'})
    if(mode==='query')g.dispatch('visibility',g.bind(inlinePick,{world,hits,views,...data},{}),[width/8,height/8,layers])
    else g.trace('visibility',{generation:g.bind(pickSurface,{world,hits,views},{}),misses:[g.bind(absent,{},{})],
        hits:[{closest:g.bind(found,{},{}),any:g.bind(maskSurface,data,{})}],
        budget:{payloadBytes:4,attributeBytes:8,stackBytes:65536,tableBytes:512}},[width,height,layers])
    return g.plan({...result,hits:{view:hits,readback:true}})
}
