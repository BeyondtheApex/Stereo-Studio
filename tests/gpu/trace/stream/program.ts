import {Renderer} from '../../../../authoring/renderer.js'
import {scene,forward,texture,vertices,type Material,type ObjectInstance,type Vertex,
    type Camera} from '../../../../authoring/standard/index.js'
import {unlit} from '../../../../authoring/standard/templates.js'
import {indexed,type Strategy} from '../../../../authoring/standard/indexed.js'
import {visibility} from '../../../../authoring/standard/visibility.js'
import {inspectTile,queryTile,traceTile,hitTile,missTile,screen,resolveTile} from 'studio/shaders'

// The streamed vertex and texture ports are device publications. The native
// owner consumes the same rest stream and packed instance rows for the AS.
export function stage(strategy:Strategy,side=64,width=1920,height=1080){
    const g=new Renderer()
    const rest:Vertex[]=[[0,0],[1,0],[0,1],[0,1],[1,0],[1,1]].map(([x,y])=>({
        position:[x!,y!,0],normal:[0,0,-1],tangent:[1,0,0,-1],uv:[x!,y!]
    }))
    const previous=vertices(g,'rest',rest)
    const mesh={vertices:g.externalBuffer('positions',previous.count),previous,parts:[{slot:0,count:6}]}
    const materials:Material[]=Array.from({length:16},(_,i)=>({
        template:unlit,baseMap:texture(g.externalImage('page.'+i,{width:side,height:side,
            format:'rgba8-unorm',semantic:'linear'}),'linear')
    }))
    const objects:ObjectInstance[]=Array.from({length:64*36},(_,i)=>({
        objectId:i+1,mesh,bounds:{center:[.5,.5,0],extent:[.5,.5,.25]},
        current:[[.75,0,0,i%64-16],[0,.75,0,Math.floor(i/64)-9],[0,0,1,.5]],palette:{0:i%16}
    }))
    const display=scene(g,{name:'stage',objects,materials:indexed(materials,strategy)})
    const views:Camera[]=[0,.25].map(x=>({
        projection:[[2/32,0,0,x*2/32-1],[0,2/18,0,-1],[0,0,1,0],[0,0,0,1]],
        position:[16-x,9,-1]
    }))
    const target=forward(g,display,{name:'stereo',width,height,views,select:visibility(),channels:['id'],
        lighting:{sun:[0,0,-1],radiance:[1,1,1]}})
    const root=g.externalAcceleration('world')
    const bytes=32*18*views.length*4
    const probe=g.buffer('probe',bytes)
    const history=g.externalBuffer('prior',bytes)
    const signal=g.buffer('signal',bytes)
    const raster=g.image('queries',{width:32,height:18,layers:views.length,format:'r32-uint',semantic:'data'})
    g.dispatch('inline',g.bind(inspectTile,{root,probe},{}),[4,3,views.length])
    g.draw({name:'fragment',vertices:3,mask:target.mask,vertex:g.bind(screen,{},{}),
        fragment:g.bind(queryTile,{root},{}),colors:[{view:raster}]})
    g.trace('trace',{generation:g.bind(traceTile,{root,history,signal},{}),
        hits:[{closest:g.bind(hitTile,{},{})}],misses:[g.bind(missTile,{},{})]},[32,18,views.length])
    const output=g.image('output',{width,height,layers:views.length,format:'r32-uint',semantic:'data'})
    g.draw({name:'hybrid',vertices:3,mask:target.mask,vertex:g.bind(screen,{},{}),
        fragment:g.bind(resolveTile,{checks:probe,results:signal,raster,base:target.color,
            identity:target.id!,depth:target.depth},{}),colors:[{view:output}]})
    return g.plan({history:{view:signal},result:{view:output,readback:true}})
}
