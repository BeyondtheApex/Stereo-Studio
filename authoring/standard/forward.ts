import type {Renderer} from '../renderer.js'
import {cameras,check,float,lightBuffers,type Buffer,type Camera,type Image,type Lighting,type Supply,type V4} from './records.js'
import {guides,type Batch,type Channel,type Scene,type SurfaceInputs} from './materials.js'

type Draw=Parameters<Renderer['draw']>[0]
type Views=ReturnType<typeof cameras>
type Color=Draw['colors'][number]
export interface Selection {
    name:string
    visible:Buffer
    status:Buffer
    command:Buffer
    masks:Buffer
    capacity:number
}
export type Selector=(g:Renderer,name:string,scene:Scene,batch:Batch,views:Views)=>
    (Selection&{vertex:Draw['vertex']})|undefined
export interface ForwardOptions {
    name:string
    width:number
    height:number
    views:readonly Camera[]
    lighting:Lighting
    channels?:readonly Channel[]
    clear?:V4
    /** Continue a previous stage in this graph. Color, depth and every
     * requested auxiliary image must contain results for the same views. */
    load?:Pick<Targets,'color'|'depth'|Channel>
    prepass?:boolean
    supplyViews?:Supply
    supplyLights?:Supply
    /** Optional GPU selection. Reused by the prepass and the main pass. */
    select?:Selector
}
export interface Targets {
    color:Image
    depth:Image
    normal?:Image
    material?:Image
    motion?:Image
    id?:Image
    shadow?:Image
    mask:number
    width:number
    height:number
    selections?:Selection[]
}

type GeometryDraw=Omit<Draw,'name'|'fragment'|'colors'|'depth'>
function drawGeometry(g:Renderer,scene:Scene,b:Batch,views:Views):GeometryDraw{
    const {geometry,previousGeometry,indices,topology,firstVertex,vertices,vertexOffset,firstInstance,instances}=b
    const {vertex}=b.material.template
    const cull=b.material.cull??b.material.template.cull
    return {vertex:vertex(g,{geometry,previousGeometry,instances:scene.instances,views:views.table}),
        indices,topology,firstVertex,vertices,vertexOffset,firstInstance,instances,cull,mask:views.mask}
}
function geometry(g:Renderer,scene:Scene,name:string,views:Views,result:Targets,select?:Selector){
    const cache=new Map<Batch,GeometryDraw>()
    return (b:Batch,i:number):GeometryDraw=>{
        const previous=cache.get(b)
        if(previous)return previous
        let draw:GeometryDraw
        const selection=select?.(g,name+'.'+i,scene,b,views)
        if(selection){
            const {vertex,...choice}=selection
            result.selections??=[]
            result.selections.push(choice)
            draw={vertex,indices:b.indices,topology:b.topology,cull:b.material.cull??b.material.template.cull,mask:views.mask,
                indirect:choice.command,vertices:b.geometry.count/64,instances:choice.capacity}
        }else draw=drawGeometry(g,scene,b,views)
        cache.set(b,draw)
        return draw
    }
}
function depthPass(g:Renderer,scene:Scene,name:string,draw:ReturnType<typeof geometry>,view:Image,load=false){
    let first=true
    for(const [i,b] of scene.batches.entries()){
        if(b.material.mode==='alpha')continue
        const t=b.material.template
        check(t.depth,'Missing coverage variant '+t.name)
        g.draw({...draw(b,i),name:name+'.'+i,fragment:t.depth(g,b.maps),colors:[],
            depth:{view,load:first&&!load?'clear':'load',write:true,compare:'less'}})
        first=false
    }
    check(!first,'Depth pass requires an opaque or clipped surface')
}
function variant(b:Batch,channels:readonly Channel[]){
    const t=b.material.template
    const variants=t.variants.filter(v=>v.channels.length===channels.length&&v.channels.every((x,i)=>x===channels[i]))
    check(variants.length===1,'Expected one '+t.name+' variant for color '+channels.join(' '))
    return variants[0]!.shade
}

// Validate the actual view. The graph checks that the addressed layers
// and mip were stored and that the selected outputs do not overlap.
function validateLoad(g:Renderer,options:ForwardOptions,channels:readonly Channel[]){
    const {load,width,height,views}=options
    if(!load)return
    check(options.clear===undefined,'Cannot clear and load color')
    for(const key of ['color','depth',...channels] as const){
        const v=load[key]
        check(v,'Missing prior attachment '+key)
        const r=g.describe(v)
        const format=key==='depth'?'depth32-float':key==='id'?'r32-uint':'rgba16-float'
        const semantic=key==='depth'?'depth':key==='color'?'linear':'data'
        check(!r.external&&r.samples===1&&r.format===format&&r.semantic===semantic&&v.count===views.length&&
            Math.max(1,Math.floor(r.width/2**v.mip))===width&&Math.max(1,Math.floor(r.height/2**v.mip))===height,
            'Incompatible prior attachment '+key)
    }
}

/** Emit ordinary graph draws. AOVs are allocated only when selected, in the
 * order declared by the fragment signature. Blend draws preserve opaque AOVs. */
export function forward(g:Renderer,scene:Scene,options:ForwardOptions):Targets{
    const {name,width,height,channels=[],clear=[0,0,0,1],lighting,prepass=false}=options
    check(channels.every(c=>guides.includes(c))&&new Set(channels).size===channels.length,'Invalid output selection')
    const shapes=scene.batches
    check(shapes.length>0,'Empty draw list')
    const opaque=shapes.some(b=>b.material.mode!=='alpha')
    check(opaque||(!channels.length&&!prepass&&!lighting.shadow),'Auxiliary passes need an opaque or clipped surface')
    for(const b of shapes){
        const t=b.material.template
        variant(b,b.material.mode==='alpha'?[]:channels)
        if((prepass||lighting.shadow)&&b.material.mode!=='alpha')check(t.depth,'Missing coverage variant '+t.name)
    }
    const prior=options.load
    validateLoad(g,options,channels)
    const views=cameras(g,name+'.views',options.views,options.supplyViews)
    const size={width,height,layers:views.layers}
    const color=prior?.color??g.image(name+'.color',{...size,format:'rgba16-float',semantic:'linear'})
    const depth=prior?.depth??g.image(name+'.depth',{...size,format:'depth32-float',semantic:'depth'})
    const result:Targets={color,depth,width,height,mask:views.mask}
    const aux=channels.map(c=>{
        const view=prior?.[c]??g.image(name+'.'+c,{...size,format:c==='id'?'r32-uint':'rgba16-float',semantic:'data'})
        result[c]=view
        return view
    })
    const rig=lightBuffers(g,name,lighting,options.supplyLights)
    const shadow=lighting.shadow
    if(shadow){
        result.shadow=g.image(name+'.shadow',{width:shadow.width,height:shadow.height,format:'depth32-float',semantic:'depth'})
        const lightView=cameras(g,name+'.lightView',[{projection:shadow.projection,position:[0,0,0]}],options.supplyViews)
        const shadowDraw=geometry(g,scene,name+'.shadowSelection',lightView,result,options.select)
        // Emit independent preparation tasks before any attachment writes.
        if(options.select)for(const [i,b] of shapes.entries())if(b.material.mode!=='alpha')shadowDraw(b,i)
        depthPass(g,scene,name+'.shadow',shadowDraw,result.shadow)
    }
    const shadowMap=result.shadow??g.image(name+'.open',{width:1,height:1,format:'depth32-float',semantic:'depth',
        initial:[float(1)]})
    const draw=geometry(g,scene,name+'.selection',views,result,options.select)
    if(options.select)for(const [i,b] of shapes.entries())draw(b,i)
    if(prepass)depthPass(g,scene,name+'.prepass',draw,depth,!!prior)
    for(const [i,b] of shapes.entries()){
        const blend=b.material.mode==='alpha'
        const load=i||prior?'load':'clear'
        const colors:Color[]=[{view:color,load,clear,blend:blend?'alpha':'opaque'}]
        if(!blend)for(const view of aux)colors.push({view,load,clear:[0,0,0,0]})
        const inputs:SurfaceInputs={...b.maps,...rig,views:views.table,shadowMap}
        const fragment=variant(b,blend?[]:channels)(g,inputs)
        g.draw({...draw(b,i),name:name+'.surface.'+i,fragment,colors,
            depth:{view:depth,load:prepass?'load':load,compare:blend?'less-equal':prepass?'equal':'less',
                write:!blend&&!prepass}})
    }
    return result
}

export interface Fullscreen {
    vertex:Draw['vertex']
    fragment:Draw['fragment']
}
/** Use the same attachment extent and mask for fullscreen algorithms. */
export function filter(g:Renderer,name:string,source:Targets,pipeline:Fullscreen):Image{
    const target=g.image(name+'.image',{width:source.width,height:source.height,layers:source.color.count,
        format:'rgba16-float',semantic:'linear'})
    g.draw({name,...pipeline,mask:source.mask,vertices:3,colors:[{view:target}]})
    return target
}
