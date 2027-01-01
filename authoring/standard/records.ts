/** Optional 3D data layouts. Every output is an ordinary renderer buffer.
 * Matrices use rows and multiply column vectors in the Slang modules. */
import type {Renderer,View} from '../renderer.js'

export type V2=readonly [number,number]
export type V3=readonly [number,number,number]
export type V4=readonly [number,number,number,number]
export type Affine=readonly [V4,V4,V4]
export type Projection=readonly [V4,V4,V4,V4]
export type Buffer=View<'buffer'>
export type Image=View<'image'>
export const identity:Affine=[[1,0,0,0],[0,1,0,0],[0,0,1,0]]
export const clipSpace:Projection=[...identity,[0,0,0,1]]

export function check(value:unknown,message:string):asserts value {
    if(!value)throw Error('Standard renderer. '+message)
}
export function uint(x:number,where:string){
    check(x===(x>>>0),'Invalid unsigned word '+where)
    return x
}
const bits=new DataView(new ArrayBuffer(4))
export function float(x:number){
    check(typeof x==='number'&&Number.isFinite(Math.fround(x)),'Invalid float')
    bits.setFloat32(0,x,true)
    return bits.getUint32(0,true)
}
export function affine(rows:Affine){
    const [a,b,c]=rows
    const determinant=a[0]*(b[1]*c[2]-b[2]*c[1])+a[1]*(b[2]*c[0]-b[0]*c[2])+a[2]*(b[0]*c[1]-b[1]*c[0])
    check(Number.isFinite(determinant)&&Math.abs(determinant)>1e-12,'Singular instance transform')
    return rows.flat().map(float)
}

export interface Table {
    readonly stride:number
    readonly words:readonly number[]
}
// Callers can substitute an externally published range or compute output for
// any table independently. An immutable initial buffer is the default.
export type Supply=(name:string,data:Table)=>Buffer
export function records(g:Renderer,name:string,stride:number,rows:readonly number[][],supply?:Supply){
    check(rows.length&&rows.every(r=>r.length*4===stride),'Invalid record width '+name)
    const words=rows.flat()
    const view=supply?supply(name,{stride,words}):g.buffer(name,words.length*4,words)
    check(view.kind==='buffer'&&view.count===words.length*4,'Unexpected range for '+name)
    return view
}
/** Record-aligned byte intervals. No changes produce an empty list. */
export function edits(before:Table,after:Table){
    const step=before.stride/4
    check(before.stride===after.stride&&before.words.length===after.words.length&&
        step>0&&Number.isInteger(step)&&before.words.length%step===0,'Incompatible update tables')
    const changes:{offset:number,words:readonly number[]}[]=[]
    let first=-1
    for(let i=0;i<=after.words.length;i+=step){
        let changed=false
        for(let k=0;k<step&&i<after.words.length;k++){
            if(before.words[i+k]!==after.words[i+k]){changed=true;break}
        }
        if(changed&&first===-1)first=i
        if(!changed&&first>=0){
            changes.push({offset:first*4,words:after.words.slice(first,i)})
            first=-1
        }
    }
    return changes
}

export interface Vertex {position:V3;normal:V3;tangent:V4;uv:V2}
export interface ParameterSet {
    base?:V4
    roughness?:number
    metallic?:number
    normalScale?:number
    cutoff?:number
    emission?:V3
    custom?:V4
}
/** Pack one Parameters row. Geometry and ray shaders may share this table. */
export function packParameters(m:ParameterSet,srgb=false){
    const {base=[1,1,1,1],roughness=1,metallic=0,normalScale=1,cutoff=0,emission=[0,0,0],custom=[0,0,0,0]}=m
    check(roughness>=0&&roughness<=1&&metallic>=0&&metallic<=1&&normalScale>=0,'Invalid material factors')
    check(base[3]>=0&&base[3]<=1&&cutoff>=0&&cutoff<=1,'Invalid base alpha or cutoff')
    return [...base,roughness,metallic,normalScale,cutoff,...emission,srgb?1:0,...custom].map(float)
}
export function vertices(g:Renderer,name:string,data:readonly Vertex[],supply?:Supply){
    return records(g,name,64,data.map(v=>{
        const [x,y,z]=v.normal,[a,b,c]=v.tangent
        check(Math.hypot(y*c-z*b,z*a-x*c,x*b-y*a)>1e-8&&Math.abs(v.tangent[3])===1,'Degenerate tangent frame')
        return [...v.position,1,...v.normal,0,...v.tangent,...v.uv,0,0].map(float)
    }),supply)
}
export function indices(g:Renderer,name:string,source:readonly number[],count:number){
    check(source.length&&source.every(i=>uint(i,name)<count),'Index outside vertex range')
    return g.buffer(name,4*source.length,source)
}
export interface Camera {
    projection:Projection
    previous?:Projection
    position:V3
}
export function packCamera(v:Camera){
    return [...v.projection.flat(),...(v.previous??v.projection).flat(),...v.position,1].map(float)
}
export function cameras(g:Renderer,name:string,views:readonly Camera[],supply?:Supply){
    check(views.length>0&&views.length<=32,'Invalid view count')
    const table=records(g,name,144,views.map(packCamera),supply)
    return {table,layers:views.length,mask:views.length===1?0:2**views.length-1}
}

export interface PointLight {at:V3;radius:number;color:V3;intensity:number}
export interface Lighting {
    sun:V3
    radiance:V3
    intensity?:number
    ambient?:V3
    reflections?:number
    points?:readonly PointLight[]
    shadow?:{projection:Projection;width:number;height:number;bias?:number}
}
export function packPointLight(p:PointLight){
    check(p.radius>=0&&p.intensity>=0,'Invalid point light')
    return [...p.at,p.radius,...p.color,p.intensity].map(float)
}
export function lightBuffers(g:Renderer,name:string,setup:Lighting,supply?:Supply){
    const {sun,radiance,intensity=1,ambient=[0,0,0],reflections=0,points=[],shadow}=setup
    check(Math.hypot(...sun)>1e-8&&intensity>=0&&reflections>=0,'Invalid sun or environment')
    const local=points.map(packPointLight)
    // A zero-light rig still requires a legal descriptor range.
    if(!local.length)local.push(Array<number>(8).fill(0))
    const lights=records(g,name+'.points',32,local,supply)
    const lighting=records(g,name+'.frame',128,[[
        ...[...sun,shadow?.bias??.0002,...radiance,intensity,...ambient,reflections].map(float),
        points.length,shadow?1:0,0,0,...(shadow?.projection??clipSpace).flat().map(float)
    ]],supply)
    return {lighting,lights}
}
