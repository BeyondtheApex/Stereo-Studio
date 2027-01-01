import {samplerKey,type Renderer,type RenderSampler,type RenderSampling} from '../renderer.js'
import {affine,check,float,identity,records,uint,type Affine,type Buffer,type Image,
        packParameters,type ParameterSet,type Supply,type V3,type V4} from './records.js'

type Draw=Parameters<Renderer['draw']>[0]
type Vertex=Draw['vertex']
type Fragment=Draw['fragment']
export type Channel='normal'|'material'|'motion'|'id'
export type MaterialSampler=Exclude<RenderSampler,'linear-less-equal'>|Omit<RenderSampling,'compare'>&{compare?:never}
export const guides=['normal','material','motion','id'] as const

export interface Geometry {
    geometry:Buffer
    previousGeometry:Buffer
    instances:Buffer
    views:Buffer
}
export interface Maps {
    materials:Buffer
    materialSampler?:MaterialSampler
    baseMap:Image
    normalMap:Image
    packedMap:Image
    baseTable?:readonly Image[]
}
export interface SurfaceInputs extends Maps {views:Buffer;shadowMap:Image;lighting:Buffer;lights:Buffer}
export interface Variant {
    channels:readonly Channel[]
    shade:(g:Renderer,inputs:SurfaceInputs)=>Fragment
}
export interface Template {
    name:string
    vertex:(g:Renderer,input:Geometry)=>Vertex
    /** Optional entry that dereferences a compacted uint2(index,viewMask) list. */
    visibleVertex?:(g:Renderer,input:Geometry&{visible:Buffer})=>Vertex
    /** Fixed sampled texture table size reflected from a Slang entry. */
    baseTableSize?:number
    depth?:(g:Renderer,input:Maps)=>Fragment
    variants:readonly Variant[]
    cull?:Draw['cull']
}
type Encoding='data'|'linear'|'srgb'
export interface Texture<E extends Encoding> {view:Image;encoding:E}
export function texture<E extends Encoding>(view:Image,encoding:E):Texture<E>{
    check(view.kind==='image'&&view.count===1,'Expected one texture layer')
    return {view,encoding}
}
export function rgba8<E extends Encoding>(g:Renderer,name:string,width:number,height:number,
        pixels:readonly number[],encoding:E){
    check(pixels.length===width*height,'Texture size '+name)
    const view=g.image(name,{width,height,format:'rgba8-unorm',initial:pixels.map(p=>uint(p,name)),
        semantic:encoding==='srgb'?'display':encoding})
    return texture(view,encoding)
}
export interface Material extends ParameterSet {
    template:Template
    sampler?:MaterialSampler
    cull?:Template['cull']
    mode?:'opaque'|'clip'|'alpha'
    baseMap?:Texture<'linear'|'srgb'>
    normalMap?:Texture<'data'>
    packedMap?:Texture<'data'>
}
export function parameters(m:Material){
    if(typeof m.sampler==='object'){
        check(m.sampler&&m.sampler.compare===undefined,'Invalid material sampler')
        samplerKey(m.sampler)
    }else check(!m.sampler||['nearest-clamp','linear-clamp','trilinear-repeat'].includes(m.sampler),'Invalid material sampler')
    const clip=m.mode==='clip',cutoff=m.cutoff??(clip?.5:0)
    check(m.mode===undefined||['opaque','clip','alpha'].includes(m.mode),'Invalid blend mode')
    check(cutoff>=0&&cutoff<=1&&(clip||m.cutoff===undefined),'Cutoff requires a clipped material')
    check(!m.baseMap||['linear','srgb'].includes(m.baseMap.encoding),'Expected a colour map')
    for(const map of [m.normalMap,m.packedMap])check(!map||map.encoding==='data','Data texture required')
    return packParameters({...m,cutoff},m.baseMap?.encoding==='srgb')
}

export interface Mesh {
    vertices:Buffer
    previous?:Buffer
    indices?:Buffer
    topology?:Draw['topology']
    parts:readonly {first?:number;count:number;offset?:number;slot:number}[]
}
/** Conservative local space bounds, covering all shader vertex displacement. */
export type Bounds={center:V3;radius:number;extent?:never}|{center:V3;extent:V3;radius?:never}
function boundRow(b:Bounds){
    const box=b.extent!==undefined
    check(box!== (b.radius!==undefined),'Expected one bounding shape')
    const size=box?[...b.extent!,0]:[0,0,0,b.radius!]
    check(size.every(x=>x>=0),'Negative bound size')
    return [...b.center,box?1:0,...size].map(float)
}
export interface ObjectInstance {
    mesh:Mesh
    objectId:number
    current?:Affine
    previous?:Affine
    tint?:V4
    flags?:number
    payload?:number
    bounds?:Bounds
    /** Slot overrides for this object only, indexed by the imported slot. */
    palette?:Readonly<Record<number,number>>
    /** Positive distance from the camera for back-to-front transparent draws. */
    distance?:number
}
interface Section {
    mesh:Mesh
    first:number
    count:number
    offset:number
    material:Material
    row:number[]
    distance:number
    key:string
    bounds?:number[]
    page?:number
}
export interface Batch {
    geometry:Buffer
    previousGeometry:Buffer
    indices?:Buffer
    topology?:Draw['topology']
    firstVertex:number
    vertices:number
    vertexOffset:number
    firstInstance:number
    instances:number
    material:Material
    maps:Maps
}
export interface Scene {
    name:string
    instances:Buffer
    bounds?:Buffer
    batches:readonly Batch[]
}
export interface SceneInput {
    name:string
    materials:readonly Material[]
    objects:readonly ObjectInstance[]
    supplyMaterials?:Supply
    supplyInstances?:Supply
    supplyBounds?:Supply
}
function region(v:Buffer|Image|undefined){
    return v&&[v.index,v.mip,v.levels,v.first,v.count]
}
function validateMesh(g:Renderer,mesh:Mesh){
    const length=mesh.vertices.count/64
    check(g.describe(mesh.vertices).format==='buffer'&&length>0&&Number.isInteger(length)&&
        (!mesh.previous||g.describe(mesh.previous).format==='buffer'&&mesh.previous.count===mesh.vertices.count),
        'Geometry stream length mismatch')
    check(mesh.parts.length>0&&(!mesh.indices||mesh.indices.first%4===0&&mesh.indices.count%4===0),'Invalid mesh ranges')
    const data=mesh.indices&&g.describe(mesh.indices).initial
    for(const {first=0,count,offset=0} of mesh.parts){
        const limit=mesh.indices?mesh.indices.count/4:length
        check(uint(first,'first')+uint(count,'count')<=limit&&count>0,'Section outside geometry')
        check(offset===(offset|0)&&(!offset||mesh.indices)&&Math.abs(offset)<length,'Invalid section vertex offset')
        if(data&&mesh.indices){
            const start=mesh.indices.first/4+first
            for(let i=start;i<start+count;i++){
                const vertex=data[i]!+offset
                check(vertex>=0&&vertex<length,'Section index outside geometry')
            }
        }
    }
}
function validateMaps(g:Renderer,m:Material){
    for(const t of [m.baseMap,m.normalMap,m.packedMap]){
        if(!t)continue
        const r=g.describe(t.view)
        const semantic=t.encoding==='srgb'?'display':t.encoding
        check(t.view.count===1&&r.samples===1&&r.format.startsWith('rgba')&&r.semantic===semantic,
            'Incompatible texture declaration '+r.name)
    }
}

/** A template may be reused across many parameter records. Keep shader and
 * texture state together and leave values, transforms and IDs in buffers. */
export function scene(g:Renderer,input:SceneInput):Scene{
    const {name,materials,objects}=input
    for(const m of materials)validateMaps(g,m)
    const table=records(g,name+'.materials',64,materials.map(parameters),input.supplyMaterials)
    const keys=new Map<Template,number>()
    const opaque=new Map<string,Section[]>(),blended:Section[]=[]
    const ids=new Set<number>()
    const checked=new Set<Mesh>()
    const bounded=!!input.supplyBounds||objects.some(o=>o.bounds!==undefined)
    for(const item of objects){
        const {mesh,objectId,current=identity,previous=current,tint=[1,1,1,1],palette,distance=0}=item
        check(uint(objectId,'objectId')>0&&!ids.has(objectId),'Missing or duplicate object id')
        ids.add(objectId)
        if(!checked.has(mesh)){validateMesh(g,mesh);checked.add(mesh)}
        if(palette)for(const k of Object.keys(palette)){
            check(mesh.parts.some(p=>String(p.slot)===k),'Override names an absent material slot')
        }
        const base=[...affine(current),...affine(previous),...tint.map(float)]
        check(!bounded||item.bounds,'Missing object bounds')
        const bounds=item.bounds&&boundRow(item.bounds)
        for(const {first=0,count,offset=0,slot} of mesh.parts){
            const index=palette?.[uint(slot,'slot')]??slot
            const m=materials[uint(index,'material')]
            check(m,'Unknown material slot '+index)
            if(!keys.has(m.template))keys.set(m.template,keys.size)
            const size=m.template.baseTableSize
            check(size===undefined||Number.isInteger(size)&&size>0&&size<=4096,'Invalid base table size')
            const page=size===undefined?undefined:Math.floor(index/size)
            const key=JSON.stringify([region(mesh.vertices),region(mesh.previous??mesh.vertices),region(mesh.indices),
                mesh.topology??'triangles',first,count,offset,keys.get(m.template),m.mode??'opaque',
                m.cull??m.template.cull??'none',samplerKey(m.sampler),
                page??region(m.baseMap?.view),region(m.normalMap?.view),region(m.packedMap?.view)])
            const row=[...base,index,objectId,uint(item.flags??0,'flags'),uint(item.payload??0,'payload')]
            const section={mesh,first,count,offset,material:m,row,distance,key,bounds,page}
            if(m.mode==='alpha'){
                check(item.distance!==undefined&&Number.isFinite(distance)&&distance>=0,'Missing transparent distance')
                blended.push(section)
            }else{
                if(!opaque.has(key))opaque.set(key,[])
                opaque.get(key)!.push(section)
            }
        }
    }
    blended.sort((a,b)=>b.distance-a.distance)
    // Only adjacent transparent draws can be folded without changing order.
    const groups=[...opaque.values()]
    for(const section of blended){
        const last=groups.at(-1)
        if(last?.[0]?.key===section.key)last.push(section)
        else groups.push([section])
    }
    const rows:number[][]=[]
    const regions:number[][]=[]
    let white:Image|undefined,normal:Image|undefined,packed:Image|undefined
    const fallback=()=>white??=rgba8(g,name+'.white',1,1,[0xffffffff],'linear').view
    const pages=new Map<string,readonly Image[]>()
    function images(page:number,size:number){
        const key=size+'/'+page
        let table=pages.get(key)
        if(!table){
            table=Array.from({length:size},(_,i)=>materials[page*size+i]?.baseMap?.view??fallback())
            pages.set(key,table)
        }
        return table
    }
    const batches=groups.map(group=>{
        const {mesh,first,count,offset,material:m,page}=group[0]!
        const firstInstance=rows.length
        for(const part of group){
            rows.push(part.row)
            if(part.bounds)regions.push(part.bounds)
        }
        const baseMap=m.baseMap?.view??fallback()
        const baseTable=page===undefined?undefined:images(page,m.template.baseTableSize!)
        const normalMap=m.normalMap?.view??(normal??=g.image(name+'.normal',{format:'rgba32-float',
            width:1,height:1,semantic:'data',initial:[.5,.5,1,1].map(float)}))
        const packedMap=m.packedMap?.view??(packed??=rgba8(g,name+'.packed',1,1,[0xffffffff],'data').view)
        return {geometry:mesh.vertices,previousGeometry:mesh.previous??mesh.vertices,indices:mesh.indices,
            topology:mesh.topology,firstVertex:first,vertices:count,vertexOffset:offset,
            firstInstance,instances:group.length,material:m,
            maps:{materials:table,materialSampler:m.sampler,baseMap,normalMap,packedMap,...(baseTable?{baseTable}:{})}}
    })
    const instances=records(g,name+'.instances',128,rows,input.supplyInstances)
    const bounds=bounded?records(g,name+'.bounds',32,regions,input.supplyBounds):undefined
    return {name,instances,bounds,batches}
}
