import {checkDrives,type Drive,type DriveIR} from './drives.js'
import type {Position as Vec3,Quaternion as Quat} from '../generated/wire.js'

import type * as Wire from '../generated/wire.js'
import {recordDefaults} from '../generated/properties.js'
import {checkContactPressure,checkWorldInput,checkWorldPaint,checkWorldInstance} from '../generated/checks.cjs'
import {checkRecord,type Input} from '../record.js'

export type Vec2 = Wire.FixtureCenter
export type Paint = Input<Wire.WorldPaint>
export type Primitive = Input<Wire.WorldShape>
export type Instance = Omit<Input<Wire.WorldInstance>,'name'|'parent'|'mass'|'grab'>
export type Collider=Instance & {geometry:Extract<Primitive,{kind:'box'|'sphere'}>}
export type Rigid = Collider & {readonly mass:number;readonly grab:boolean}
export type Solid = Collider & {readonly mass:0;readonly grab:false}
export type Body=Rigid|Solid
export type Pressure = Input<Wire.ContactPressure>
export type Hand = Input<Wire.HandFixture>
export type Prop = Input<Wire.PropFixture>
export type Desk = Input<Wire.TableFixture>
export type Dynamics = Input<Wire.SurfaceFixture>
/** Without a body, at is a world location. On a body it is a local
 * offset in metres and follows the same pose as the draw. */
export type Light<B extends string=never> = Omit<Input<Wire.WorldLamp>,'body'>&{readonly body?:B}
export type LightRig<B extends string=never> = Omit<Input<Wire.LightRig>,'points'>&{readonly points:readonly Light<B>[]}
type Objects = Readonly<Record<string,Instance|Body>>
type BodyKeys<T extends Objects> = {
    [K in keyof T]:T[K] extends Solid?never:T[K] extends Rigid?K:never
}[keyof T]&string
export type Force<T extends string>=Omit<Input<Wire.ForceInput>,'id'|'body'>&{readonly body:T}
export type PhysicalSet=Input<Wire.PhysicsInput>
export interface SetOptions<T extends Objects,P extends PhysicalSet=PhysicalSet> {
    readonly objects:T
    readonly physics?:PhysicalSet
    readonly lights?:LightRig<Bindable<NoInfer<T>,NoInfer<P>>>
    readonly drives?:readonly Drive<BodyKeys<NoInfer<T>>|'$prop'>[]
    readonly forces?:readonly Force<BodyKeys<NoInfer<T>>|'$prop'>[]
    /** Shaded geometry in local body space, with no additional colliders.
     * Transforms are sampled from the same solver slot as the parent. */
    readonly parts?:Readonly<Partial<Record<BodyKeys<NoInfer<T>>|'$prop',readonly Instance[]>>>
    readonly scenery?:readonly Instance[]
}
declare const boundNames:unique symbol
declare const drivenNames:unique symbol
type Bindable<T extends Objects,P extends PhysicalSet>={
    [K in keyof T]:T[K] extends Body?K:never
}[keyof T]&string | (P extends {prop:Prop}?'$prop':never) | (P extends {hand:Hand}?'$hand':never)
export type WorldIR<B extends string=string,D extends string=string>=Omit<Input<Wire.WorldInput>,'instances'|'drives'>&{
    readonly [drivenNames]?:D
    readonly [boundNames]?:B
    readonly instances:readonly ((Instance|Body)&Pick<Input<Wire.WorldInstance>,'name'|'parent'>)[]
    readonly drives?:readonly DriveIR[]
}
export function paint(rgb:Vec3,roughness=.55,finish:Paint['finish']='matte'):Paint{
    const result={rgb,roughness,finish}
    checkRecord(checkWorldPaint,result,'paint')
    return result
}
export function yaw(angle:number):Quat{return [0,Math.sin(angle*.5),0,Math.cos(angle*.5)]}
export function box(center:Vec3,size:Vec3,paint:Paint,rotation?:Quat):Collider{
    return {center,geometry:{kind:'box',size},paint,...(rotation?{rotation}:{})}
}
export function sphere(center:Vec3,radius:number|Vec3,paint:Paint,sides=32):Collider{
    const radii:Vec3=typeof radius==='number'?[radius,radius,radius]:radius
    return {center,geometry:{kind:'sphere',radii,sides},paint}
}
export function tube(start:Vec3,end:Vec3,radii:number|Vec2,paint:Paint,sides=32,caps=true):Instance{
    return {center:start,paint,geometry:{kind:'tube',end,radii:typeof radii==='number'?[radii,radii]:radii,sides,caps}}
}
export function mesh(center:Vec3,vertices:readonly Vec3[],indices:readonly number[],paint:Paint):Instance{
    return {center,geometry:{kind:'mesh',vertices,indices},paint}
}
export function solid(shape:Collider):Solid{return {...shape,mass:0,grab:false}}
export function dynamic(shape:Collider,mass:number,grab=true):Rigid{
    const body={...shape,mass,grab}
    checkRecord(checkWorldInstance,{...body,name:'body'},'body')
    if(mass<.001)throw new Error('Body mass is too small')
    return body
}
function checkObject(o:WorldIR['instances'][number]){
    const {name,geometry:g}=o
    if(o.rotation&&Math.abs(Math.hypot(...o.rotation)-1)>=.001)throw new Error(name+' rotation length')
    if(('mass' in o)!==('grab' in o))throw new Error(name+' needs mass and grab together')
    if('mass' in o){
        if(o.when||o.parent)throw new Error(name+' cannot be a conditional or parented collider')
        if(!o.mass&&o.grab)throw new Error('Cannot pick up a static collider')
        if(o.mass&&o.mass<.001)throw new Error('Body mass is too small')
        if(g.kind!=='sphere'&&g.kind!=='box')throw new Error('Collision geometry must be a sphere or box')
        if(g.kind==='sphere'&&!g.radii.every(x=>x===g.radii[0]))throw new Error(name+' requires a spherical collision shape')
    }
    if(g.kind==='tube'&&Math.hypot(...g.end.map((v,i)=>v-o.center[i]!))<=1.e-6)throw new Error(name+' has zero length')
    if(g.kind==='mesh'){
        if(g.indices.length%3)throw new Error(name+' requires indexed triangles')
        for(const j of g.indices)if(j>=g.vertices.length)throw new Error(name+' bad index')
    }
}
/** Only physical bodies may drive a pose, light or camera. Parts are local geometry. */
export function bodyNames(scene?:WorldIR){
    const names=new Set<string>()
    if(scene?.physics.hand)names.add('$hand')
    if(scene?.physics.prop)names.add('$prop')
    for(const part of scene?.instances??[])if('mass' in part&&!part.parent)names.add(part.name)
    return names
}
/** Bind to the actual solved pose. Offset is in metres and defaults to world space. */
export function bodyAnchor<B extends string,const K extends NoInfer<B>>(scene:WorldIR<B>,body:K,
        options:{space?:'world'|'body';offset?:Vec3}={}){
    if(!bodyNames(scene).has(body))throw new Error('Unknown body '+body)
    return {body,...options} as const
}
/** Apply compression to a grasped sphere. Depth is in metres. The dynamic
 * contact.pressure channel can attenuate this envelope during a take. */
export function handPressure<B extends string,D extends string>(scene:WorldIR<B,D>,pressure:Pressure={}):WorldIR<B,D>{
    const {hand}=scene.physics
    if(!hand)throw new Error('Hand pressure needs a physical hand')
    const physics={...scene.physics,hand:{...hand,pressure}}
    checkPressure(physics)
    return {...scene,physics}
}
export function checkPressure(physics:PhysicalSet){
    const p=physics.hand?.pressure
    if(p===undefined)return
    checkRecord(checkContactPressure,p,'world/physics/hand/pressure')
    if(!physics.prop||physics.prop.radius<.015)
        throw new Error('Invalid hand pressure or missing prop of radius at least 15 mm')
}

/** Select the reaction exerted on the lead by one or more world-space
 * translation drives. The targets are the points held by the performer. */
export function driveReaction<D extends string,const K extends readonly [NoInfer<D>,...NoInfer<D>[]]>(
    scene:WorldIR<string,D>,...drives:K
){
    checkDriveReaction(scene,drives)
    return {drives} as const
}
export function checkDriveReaction(scene:WorldIR|undefined,drives:readonly string[]){
    if(!drives.length||new Set(drives).size!==drives.length)throw new Error('Expected unique support drives')
    const valid=new Set<string>(),disabled=new Set<string>()
    for(const d of scene?.drives??[]) ((d.maxForce??recordDefaults.DriveInput.maxForce)>0?valid:disabled).add(d.body)
    for(const name of drives)if(!valid.has(name)||disabled.has(name))
        throw new Error('Support requires a translation drive for '+name)
}

export function world<const T extends Objects,const P extends PhysicalSet={},
    const D extends BodyKeys<NoInfer<T>>|'$prop'=never>(
    {objects,physics:config,lights,forces=[],drives=[],parts,scenery=[]}:
        Omit<SetOptions<T,P>,'drives'>&{physics?:P;drives?:readonly Drive<D>[]}):WorldIR<Bindable<T,P>,D>{
    const physics:PhysicalSet=config??{}
    const entries=Object.entries(objects)
    const ids=new Map<string,number>()
    const instances=[...entries.map(([name,o],index)=>{
        if(!/^[A-Za-z_][A-Za-z0-9_.-]{0,95}$/.test(name))throw new Error('Invalid object id '+name)
        if('mass' in o&&o.mass>0)ids.set(name,index+1)
        return {name,...o}
    }),...scenery.map((o,i)=>{
        const name='@'+i
        if('mass' in o)throw new Error('Physics object requires a name')
        return {name,...o}
    })]
    if(physics.prop)ids.set('$prop',0)
    const all:WorldIR['instances'][number][]=[...instances]
    for(const [body,pieces] of Object.entries<readonly Instance[]|undefined>(parts??{})){
        const id=ids.get(body)
        if(id===undefined||!Array.isArray(pieces))throw new Error('Visual parts require a dynamic parent')
        for(const part of pieces){
            const name='@part.'+all.length
            if('mass' in part||'parent' in part)throw new Error('A visual part cannot be another body or nested part')
            all.push({...part,name,parent:{id,body}})
        }
    }
    const commands=forces.map(it=>{
        const id=ids.get(it.body)
        if(id===undefined)throw new Error('Force needs a dynamic body in this world')
        return {...it,id}
    })
    const tracks=drives.map(d=>{
        const id=ids.get(d.body)
        if(id===undefined)throw new Error('Drive needs a dynamic body in this world')
        return {...d,id}
    })
    const result={version:1,instances:all,physics,...(lights?{lights}:{}),forces:commands,...(tracks.length?{drives:tracks}:{})} as const
    checkWorld(result)
    return result
}

/** The SDK and the verifier of a previously baked package use this same
 * admission path. Ids must still identify the body with the supplied name. */
export function checkWorld(input:WorldIR,duration=3600,physicalEnd=3600){
    checkRecord(checkWorldInput,input,'world')
    const scene:WorldIR=input
    const {physics,instances,lights,forces,drives}=scene
    const dynamic=(id:number,body:string)=>{
        if(!id)return body==='$prop'&&physics.prop!==undefined
        const target=instances[id-1]
        return target?.name===body&&'mass' in target&&target.mass>0&&!target.parent
    }
    checkPressure(physics)
    const names=new Set(['$prop','$hand'])
    let colliders=0,vertices=0,triangles=0
    for(const [index,part] of instances.entries()){
        if(names.has(part.name))throw new Error('Duplicate world name '+part.name)
        names.add(part.name)
        checkObject(part)
        if('mass' in part&&++colliders>2048)throw new Error('Too many colliders')
        const g=part.geometry
        switch(g.kind){
            case 'box':vertices+=24;triangles+=12;break
            case 'sphere':vertices+=(g.sides+1)**2;triangles+=2*g.sides**2;break
            case 'tube':vertices+=g.sides*10;triangles+=g.sides*4;break
            case 'mesh':vertices+=g.vertices.length;triangles+=g.indices.length/3;break
        }
        if(vertices>=4000000||triangles>=6000000)throw new Error('Static batch exceeds staging limit')
        if(part.parent&&(part.parent.id>index||!dynamic(part.parent.id,part.parent.body)))
            throw new Error('Invalid visual parent')
    }
    if(lights){
        const bodies=bodyNames(scene)
        for(const l of lights.points)if(l.body!==undefined&&!bodies.has(l.body))throw Error('Unknown light body '+l.body)
    }
    for(const f of forces){
        if(!dynamic(f.id,f.body))throw new Error('Force applied to missing or static body')
        if(f.end<=f.start||f.end>duration||Math.fround(f.end)<=Math.fround(f.start))throw new Error('Invalid force interval')
    }
    if(drives){
        checkDrives(drives)
        for(const d of drives){
            if(!dynamic(d.id,d.body))throw new Error('Invalid drive reference')
            if(d.end>(d.clock==='animation'?duration:physicalEnd))throw new Error('Drive interval outside its clock')
        }
    }
}
