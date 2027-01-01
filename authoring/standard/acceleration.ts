import type {RayBuild,RayInstance,RayTriangles,Renderer} from '../renderer.js'
import type {Batch,Scene} from './materials.js'
import {check,uint,type V4} from './records.js'

export interface TriangleOptions {
    mode:RayBuild['mode']
    budget?:RayBuild['budget']
    mask?:(objectId:number)=>number
    record?:(objectId:number,material:number)=>number
}

function range(g:Renderer,b:Batch,name:string):RayTriangles{
    const {geometry,firstVertex:first,vertices:count,vertexOffset:offset}=b
    const stride=64
    const total=geometry.count/stride
    check(g.describe(geometry).format==='buffer'&&geometry.first%4===0&&Number.isInteger(total)&&
        uint(first,'firstVertex')+uint(count,'vertices')<=(b.indices?b.indices.count/4:total)&&
        count>0&&count%3===0,'Invalid triangle range')
    if(!b.indices){
        check(!offset,'Non-indexed geometry cannot use a vertex offset')
        return {positions:g.slice(geometry,first*stride,count*stride),vertices:count,stride}
    }
    const data=g.describe(b.indices).initial
    check(data&&b.indices.first%4===0&&b.indices.count%4===0&&offset===(offset|0)&&Math.abs(offset)<total,
        'Expected immutable indices')
    const start=b.indices.first/4+first
    for(let i=start;i<start+count;++i){
        const vertex=data[i]!+offset
        check(vertex>=0&&vertex<total,'Triangle index outside geometry')
    }
    // Vulkan AS firstVertex is unsigned. Rebase negative draw offsets once
    // while authoring and expose the additional index allocation in the IR.
    const base=Math.max(offset,0)
    const indices=offset<0?g.buffer(name,count*4,data.slice(start,start+count).map(v=>v+offset)):
        g.slice(b.indices,first*4,count*4)
    return {positions:base?g.slice(geometry,base*stride,(total-base)*stride):geometry,
        vertices:total-base,stride,indices}
}

/** Share a BLAS for repeated vertex/index ranges, with one TLAS entry per
 * standard instance row (including each material section of one object).
 * InstanceIndex() addresses the raster row. InstanceID() is its object id. */
export function triangleGeometry(g:Renderer,name:string,scene:Scene,options:Pick<TriangleOptions,'mask'|'record'>={}){
    check(scene.batches.length,'Missing triangle geometry')
    const table=scene.instances
    const source=g.describe(table)
    const meshes:RayTriangles[]=[]
    const byRange=new Map<string,number>()
    const mapping:number[]=[]
    for(const b of scene.batches){
        check((b.topology??'triangles')==='triangles','Expected triangle topology')
        check(b.material.mode!=='alpha','Transparent triangles require an explicit visibility policy')
        const opaque=b.material.mode!=='clip'
        check(b.firstInstance===mapping.length&&uint(b.instances,'instances')>0&&mapping.length+b.instances<=65536,
            'Invalid instance range')
        g.describe(b.geometry)
        if(b.indices)g.describe(b.indices)
        const key=JSON.stringify([b.geometry,b.indices,b.firstVertex,b.vertices,b.vertexOffset,opaque])
        let mesh=byRange.get(key)
        if(mesh===undefined){
            mesh=meshes.length
            byRange.set(key,mesh)
            meshes.push({...range(g,b,name+'.rebased'+mesh),opaque})
        }
        for(let i=0;i<b.instances;++i)mapping.push(mesh)
    }
    check(source.format==='buffer'&&table.first%4===0&&table.count===mapping.length*128&&
        source.initial&&table.first+table.count<=source.width,'Expected initial standard instance rows')
    const data=Uint32Array.from(source.initial.slice(table.first/4,(table.first+table.count)/4))
    const values=new Float32Array(data.buffer)
    const row=(i:number):V4=>[values[i]!,values[i+1]!,values[i+2]!,values[i+3]!]
    const first=new Map<number,number>()
    const seen=new Set<number>()
    const instances:RayInstance[]=[]
    for(let i=0;i<data.length;i+=32){
        const id=data[i+29]!,mesh=mapping[i/32]!
        const key=id*65536+mesh
        const previous=first.get(id)
        check(id>0&&id<=0xffffff&&!seen.has(key)&&
            (previous===undefined||data.subarray(i,i+12).every((v,j)=>v===data[previous+j])),
            'Invalid or duplicate ray object id')
        first.set(id,i)
        seen.add(key)
        const mask=options.mask?options.mask(id):255
        check(uint(mask,'mask')<=255,'Invalid ray mask')
        const record=options.record?options.record(id,data[i+28]!):0
        check(uint(record,'record')<64,'Invalid shader record')
        instances.push({id,mask,mesh,record,transform:[...row(i),...row(i+4),...row(i+8)]})
    }
    return {meshes,placements:instances,instances:table}
}
export function triangleScene(g:Renderer,name:string,scene:Scene,options:TriangleOptions){
    const {meshes,placements,instances}=triangleGeometry(g,name,scene,options)
    const world=g.acceleration(name,meshes,{instances:placements,mode:options.mode,budget:options.budget})
    return {world,meshes,instances}
}
