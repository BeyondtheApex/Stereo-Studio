import {checkGraph} from './scene/graph.js'
import {validateCompute,validateComputeDocument,validatePresentation} from './compute.js'
import type {BehaviorAction,BehaviorCondition,BehaviorPlan,BehaviorRule,PropertyAddress,ComputeDocument,ComputePlan,MotionSourceInput,ClipLayerInput,ClipBlendMode,ClipRootMode} from './generated/wire.js'
import {computeDocumentFormat,startupContractFormat,presentationContractFormat} from './generated/properties.js'
export * from './compute.js'
export {solverInput} from './solver-input.js'
export * from './retarget.js'
export * from './sampling.js'
import {checkMaterials} from './materials.js'
export {emissionFrom} from './materials.js'
export * from './launch.js'
export {bindings} from './bindings.js'
import {allowed,ensure,object,range,vector} from './scene/validate.js'
import {canonicalTrack,checkedValue,propertyId,type Motion,type Track,type Target,type Value} from './scene/tracks.js'
import {checkAnchor,checkDirection,type Direction,type Anchor,type BodyAnchor,type GazePlacement} from './direction.js'
export type {Anchor,ActorAnchor,BodyAnchor,Direction,Framing,Reach,SurfaceFit,Landmark} from './direction.js'
import {schedule,checkTimeMap,type Sequence,type TimeKey} from './scene/sequence.js'
import {checkWorld,checkDriveReaction,bodyNames,type WorldIR} from './scene/world.js'
import {checkShader,type ShaderPlan} from './scene/shading.js'

import {properties,limits,contractVersion,programFormat} from './generated/properties.js'
import type {GraphNode,Reaction,HandKey,Output,OutputPlan,Position,ProgramFormat,ContractVersion,RuntimePlan,RuntimePreset,StartupContract,PresentationPlan,PresentationContract} from './generated/wire.js'
import {checkStudioDocument,checkRuntimePlan,checkStartupContract,checkPresentationContract,checkBehaviorPlan,checkSkeletonInput,checkCastInput,checkOutputPlan,checkOutput,checkHandKey,checkContractVersion,checkReaction} from './generated/checks.cjs'
import {checkRecord} from './record.js'
import type {JointEase,BoneKeyInput,RootKeyInput,FootKeyInput,LocomotionInput,ExpressionKeyInput,ExpressionInput,ScalarInput,HandDetail,Quaternion} from './generated/wire.js'

// Public studio scene composition. Domain programs use renderer.ts or runtime.ts directly.
// Keep validation internals and generated shader bindings out of the author-facing API.
export {propertyId,keyframes,tween,bake,hold,parallel,overrideTracks,sequence,
        type Target,type PropertyId,type Value,type Key,type Track,type Motion} from './scene/tracks.js'
export {asset} from './scene/assets.js'
export {sensor,type CameraSensor} from './scene/camera-sensor.js'
export {dolly,type ShotKey} from './scene/camera.js'
export {drivePath,type Drive,type DriveKey} from './scene/drives.js'
export {graph,checkGraph,type RenderGraph,type Handle,type Op} from './scene/graph.js'
export type {Divisor,FilterMap,ImageKind,Kernel,Reads} from './scene/filters.js'
export {lensFilters,throughLens,type Objective} from './scene/lens.js'
export {pointSpread,type LensPrecision,type LensTap} from './scene/optics.js'
export {montage,performance,type HandClip,type Performance as HandPerformance} from './scene/performance.js'
export {raster,type Contracts,type Raster,type RasterLibrary} from './scene/raster.js'
export {bindRecording,gesture,recording,stroke,type Recording,type Side} from './scene/recording.js'
export {schedule,type FeedbackTrigger,type HandSample,type InputTrack,type Lease,type Load,type Mark,
        type Owner,type Pulse,type Sequence,type Support,type TimeKey} from './scene/sequence.js'
export {animate,bind,masked,prependSurface,shading,withFilters,type Bindings,type Entry,type Float2,type Float3,
        type Float4,type Invocation,type Layout,type ShaderPlan,type Slot,type UniformCurve,
        type Value as UniformValue} from './scene/shading.js'
export {rotary,shutter,type ResponseCurve,type Shutter} from './scene/shutter.js'
export {bodyAnchor,box,driveReaction,dynamic,handPressure,mesh,paint,solid,sphere,tube,world,yaw,
        type Body,type Collider,type Desk,type Dynamics,type Force,type Hand,type Instance,type Light,
        type LightRig as SceneLights,type Paint,type PhysicalSet,type Pressure,type Primitive,type Prop,
        type Rigid,type SetOptions,type Solid,type Vec2,type WorldIR} from './scene/world.js'
export * from './generated/wire.js'
export {runtimeDefaults,runtimeClockInfo} from './generated/properties.js'
export {properties,contractDigest,contractVersion} from './generated/properties.js'
export type Vec3 = Position
export type Quat = Quaternion  // xyzw

// Authors may augment this interface in their own TypeScript module. A macro
// returns ordinary motion and introduces no runtime opcode or user callback.
export interface StudioMacros {}
const macros=new Map<string,(parameters:never)=>Motion>()
type MacroName=keyof StudioMacros & string
export function registerMacro<K extends MacroName>(name:K,expand:(parameters:StudioMacros[K])=>Motion):void {
    ensure(!macros.has(name),'duplicate macro '+name)
    macros.set(name,expand)
}
export function useMacro<K extends MacroName>(name:K,params:StudioMacros[NoInfer<K>]):Motion {
    const expand=macros.get(name)
    ensure(expand,'unknown macro '+name)
    return expand(params as never)
}

// Literal metadata emitted by studio_inspect --types. Passing the rig as a
// const generic narrows both named and numeric clip references and all masks.
export interface RigDescription {
    readonly asset:string
    readonly seatBaseline?:number
    readonly morphs?:readonly string[]
    readonly clips:readonly {readonly name:string;readonly index:number;readonly duration:number}[]
    readonly joints:readonly string[]
}
export type RigJoint<R extends RigDescription>=R['joints'][number]
export type RigClip<R extends RigDescription>=R['clips'][number]['name']|R['clips'][number]['index']
export type LayerMode=ClipBlendMode
export type ClipLayer<R extends RigDescription=RigDescription> = LayerOf<RigJoint<R>,RigClip<R>>
type LayerOf<J extends string, C extends string|number> =
    Omit<ClipLayerInput,'clip'|'mask'|'source'|'rootMotion'>&{clip:C;mask?:readonly J[]}
export type BodyEase=JointEase
export type LocalRotation<R extends RigDescription=RigDescription> = RotationOf<RigJoint<R>>
type RotationOf<J extends string>={
    joint:J; weight?:number
    keys:readonly BoneKeyInput[]
} & ({space?:'local';mode?:LayerMode}|{space:'actor';mode:'additive'})
// Root positions and sole anchors are in the same sequence frame. Its origin,
// horizontal orientation and height come from the current actor instance.
// Pelvis offset is in the body's facing frame. Plant keys hold [t,next.t).
export type RootKey=RootKeyInput
export type FootKey=FootKeyInput
export type Locomotion=Omit<LocomotionInput,'root'|'left'|'right'>&{
    root?:readonly RootKey[];right?:readonly FootKey[];left?:readonly FootKey[]
}
function checkLocomotion(value:Locomotion,duration:number):Locomotion {
    ensure(value.root!==undefined||value.left!==undefined||value.right!==undefined,'missing locomotion tracks')
    const output:Locomotion={...value}
    for(const side of ['root','left','right'] as const) {
        const keys=value[side]
        if(keys===undefined)continue
        let last=-1,previous:FootKey|undefined
        const legs:FootKey[]=[]
        for(const k of keys as readonly FootKey[]) {
            range(k.t,0,duration,side+' time')
            ensure(Math.fround(k.t)>last,'locomotion keys must increase at float precision')
            last=Math.fround(k.t)
            if(side==='root')continue
            const rotation=k.rotation===undefined?[0,0,0,1] as const:checkedValue('actor.rightRotation',k.rotation) as Quat
            ensure(!k.kneeWeight||!!k.knee,'weighted knee needs a pole')
            ensure(!k.plant||((k.weight??1)===1&&(k.rotationWeight??1)===1),'planted foot requires full weight')
            if(previous?.plant) {
                const a=previous.position,b=k.position,q=previous.rotation!
                ensure(Math.hypot(a[0]-b[0],a[1]-b[1],a[2]-b[2])<.0001&&
                    Math.abs(q[0]*rotation[0]+q[1]*rotation[1]+q[2]*rotation[2]+q[3]*rotation[3])>.999999,
                    'plant interval changes anchor; release the foot before its next step')
            }
            previous={...k,rotation}
            legs.push(previous)
        }
        if(side!=='root')output[side]=legs
    }
    return output
}
export type FingerTarget=`${'left'|'right'}.${'thumb'|'index'|'middle'|'ring'|'little'}`
export type RigMorph<R extends RigDescription>=NonNullable<R['morphs']>[number]
export type ScalarKey=ExpressionKeyInput
export type ScalarTrack<Name extends string=string>=Omit<ScalarInput,'target'|'keys'>&{
    target:Name;keys:readonly ScalarKey[]
}
export type ExpressionTrack<Name extends string=string>=ScalarTrack<Name>&Pick<ExpressionInput,'optional'>
function checkedScalars<Name extends string>(tracks:readonly ScalarTrack<Name>[],duration:number,
                                            digits:boolean,count:{keys:number}):ScalarTrack<Name>[] {
    const used=new Set<string>()
    return tracks.map((track:ScalarTrack<Name>)=>{
        ensure(!used.has(track.target),'duplicate scalar target')
        if(digits)ensure(/^(right|left)\.(thumb|index|middle|ring|little)$/.test(track.target),'unknown finger')
        used.add(track.target)
        count.keys+=track.keys.length
        ensure(count.keys<=65536,'skeleton key limit')
        let previous=-1
        const keys=track.keys.map((key:ScalarKey)=>{
            range(key.t,0,duration,'scalar time')
            ensure(Math.fround(key.t)>previous,'scalar keys must increase at float precision')
            previous=Math.fround(key.t)
            range(key.value,digits?(track.mode==='additive'?-1:0):-2,digits?1:2,'scalar value')
            return {...key,ease:key.ease??'smooth' as const}
        })
        return {...track,keys}
    })
}
export type Skeleton<R extends RigDescription=RigDescription> = SkeletonOf<RigJoint<R>,RigClip<R>,RigMorph<R>>
type SkeletonOf<J extends string,C extends string|number,M extends string=string> = {
    expressions?:readonly ExpressionTrack<M>[]
    fingers?:readonly ScalarTrack<FingerTarget>[]
    asset?:string
    /** Add fitted nail geometry on supported hands. Default is the original mesh. */
    handDetail?:HandDetail
    /** Soften skin transitions near inferred digits without changing the rig. */
    stabilizeHandSkin?:boolean
    locomotion?:Locomotion
    clips?:readonly LayerOf<J,C>[]
    bones?:readonly RotationOf<J>[]
}
export function skeleton<const R extends RigDescription>(rig:R,spec:NoInfer<Omit<Skeleton<R>,'asset'>>):SkeletonOf<RigJoint<R>,RigClip<R>,RigMorph<R>> {
    for(const layer of spec.clips??[]) {
        ensure(rig.clips.some(c=>c.name===layer.clip||c.index===layer.clip),'unknown clip '+layer.clip)
        for(const bone of layer.mask??[]) ensure(rig.joints.includes(bone),'unknown mask root '+bone)
    }
    for(const bone of spec.bones??[])ensure(rig.joints.includes(bone.joint),'unknown joint '+bone.joint)
    for(const channel of spec.expressions??[])
        ensure(rig.morphs?.includes(channel.target),'unknown expression '+channel.target)
    return {...spec,asset:rig.asset}
}
export type RootMotion=ClipRootMode
export type MotionSources=Readonly<Record<string,RigDescription>>
export type RetargetOptions<R extends RigDescription,S extends RigDescription>=
    Omit<MotionSourceInput,'id'|'asset'|'joints'|'root'>&{
        joints?:Readonly<Partial<Record<RigJoint<S>,RigJoint<R>>>>
        root?:RigJoint<S>
    }
type SourceIR=MotionSourceInput
export type MotionLayer<R extends RigDescription,S extends MotionSources>=
    (ClipLayer<R>&{source?:never;rootMotion?:never})|
    {[K in Extract<keyof S,string>]:LayerOf<RigJoint<R>,RigClip<S[K]>>&{source:K;rootMotion?:RootMotion}}[Extract<keyof S,string>]
export type LibraryScore<R extends RigDescription,S extends MotionSources>=
    Omit<Skeleton<R>,'asset'|'clips'>&{
        sources?:{[K in keyof S]?:RetargetOptions<R,S[K]>}
        clips:readonly MotionLayer<R,S>[]
    }
export type SkeletonIR=Omit<SkeletonOf<string,string|number>,'clips'>&{
    sources?:readonly SourceIR[]
    clips?:readonly (ClipLayer&{source?:string;rootMotion?:RootMotion})[]
}
// Source ids narrow clip names and source joint names, while the target rig
// constrains masks, retarget destinations, bone edits and expressions.
export function library<const R extends RigDescription,const S extends MotionSources>(
    rig:R,sources:S,spec:NoInfer<LibraryScore<R,S>>
):SkeletonIR {
    const entries:SourceIR[]=[]
    for(const [id,src] of Object.entries(sources)) {
        const opts=spec.sources?.[id] as RetargetOptions<RigDescription,RigDescription>|undefined
        if(opts?.root!==undefined)ensure(src.joints.includes(opts.root),'unknown source root '+opts.root)
        for(const [from,to] of Object.entries(opts?.joints??{})) {
            ensure(src.joints.includes(from),'unknown source joint '+from)
            ensure(to!==undefined&&rig.joints.includes(to),'unknown target joint '+to)
        }
        entries.push({...opts,id,asset:src.asset})
    }
    for(const name of Object.keys(spec.sources??{}))ensure(Object.hasOwn(sources,name),'unknown source '+name)
    const {sources:_,clips,...tracks}=spec
    const rest=skeleton(rig,tracks as Omit<Skeleton<R>,'asset'>)
    for(const layer of clips) {
        const id=layer.source
        if(id!==undefined)ensure(Object.hasOwn(sources,id),'unknown motion source '+id)
        const src=id===undefined?rig:sources[id]!
        ensure(src.clips.some(c=>c.name===layer.clip||c.index===layer.clip),'unknown clip '+layer.clip)
        for(const root of layer.mask??[])ensure(rig.joints.includes(root),'unknown mask root '+root)
    }
    return {...rest,sources:entries,clips}
}
export function axisAngle(axis:Vec3,radians:number):Quat {
    vector(axis,3,-1e12,1e12,'axis')
    const len=Math.hypot(...axis)
    ensure(len>1e-8&&Number.isFinite(radians),'quaternion needs an axis and finite angle')
    const k=Math.sin(radians*.5)/len
    return [k*axis[0],k*axis[1],k*axis[2],Math.cos(radians*.5)]
}
function sourcePath(path:unknown) {
    ensure(typeof path==='string','invalid asset path')
    const length=Array.from(path).length
    ensure(length>=limits.minRigPath&&length<=limits.maxRigPath&&!path.startsWith('/')&&!path.split('/').includes('..')&&
        !/[\\:\x00]/.test(path)&&!path.includes('//')&&/\.gl(?:b|tf)$/.test(path),'invalid asset path')
}
function checkSources(catalog:readonly SourceIR[]|undefined):Set<string> {
    const known=new Set<string>()
    if(catalog===undefined)return known
    for(const src of catalog) {
        ensure(!known.has(src.id),'invalid motion source id')
        known.add(src.id)
        sourcePath(src.asset)
        if(src.joints!==undefined) {
            const targets=Object.values(src.joints)
            ensure(new Set(targets).size===targets.length,'invalid source joint mapping')
        }
    }
    return known
}
function checkSkeleton(spec:SkeletonIR,duration:number):SkeletonIR {
    checkRecord(checkSkeletonInput,spec as unknown,'skeleton')
    if(spec.asset!==undefined)sourcePath(spec.asset)
    const known=checkSources(spec.sources),used=new Set<string>()
    const clips=spec.clips===undefined?[]:spec.clips
    const bones=spec.bones===undefined?[]:spec.bones
    for(const layer of clips){
        if(layer.source!==undefined) {
            ensure(known.has(layer.source),'unknown motion source')
            used.add(layer.source)
        }
        if(layer.rootMotion!==undefined) {
            ensure(layer.source!==undefined,'rootMotion requires a source')
            if(layer.rootMotion==='extract') {
                ensure(layer.mode!=='additive','root extraction requires override mode')
                ensure(spec.locomotion?.root===undefined,'conflicting extracted and authored root motion')
            }
        }
        ensure(layer.end<=duration&&Math.fround(layer.end)>Math.fround(layer.start),'clip needs positive duration within the animation')
        ensure((layer.fadeIn??0)<=duration&&(layer.fadeOut??0)<=duration&&
               (layer.fadeIn??0)+(layer.fadeOut??0)<=layer.end-layer.start+1e-7,'fades exceed interval')
        if(layer.mask!==undefined)
            ensure(new Set(layer.mask).size===layer.mask.length,'duplicate mask root')
    }
    const names=new Set<string>()
    let count=0
    const result:LocalRotation[]=bones.map((bone:LocalRotation)=>{
        ensure(bone.space!=='actor'||bone.mode==='additive','actor-space tracks must be additive')
        ensure(typeof bone.joint==='string'&&!!bone.joint&&!names.has(bone.joint),'duplicate or missing joint')
        names.add(bone.joint)
        count+=bone.keys.length
        ensure(count<=65536,'skeleton key limit')
        let time=-1
        return {...bone,keys:bone.keys.map((key:LocalRotation['keys'][number])=>{
            range(key.t,0,duration,'bone time')
            ensure(Math.fround(key.t)>time,'bone keys must increase at float precision')
            time=Math.fround(key.t)
            return {t:key.t,value:checkedValue('actor.rightRotation',key.value) as Quat,ease:key.ease??'smooth'}
        })}
    })
    ensure(known.size===used.size,'unused motion source')
    const skeleton={...spec,clips,bones:result}
    const total={keys:count}
    if(spec.expressions!==undefined)skeleton.expressions=checkedScalars(spec.expressions,duration,false,total)
    if(spec.fingers!==undefined)skeleton.fingers=checkedScalars(spec.fingers,duration,true,total)
    if(spec.locomotion!==undefined)skeleton.locomotion=checkLocomotion(spec.locomotion,duration)
    return skeleton
}

export type ActorTarget=Extract<Target,`actor.${string}`>
export type Performance={
    readonly skeleton:SkeletonIR
    readonly motion?:Motion<ActorTarget>
    /** Local clock. Defaults to the film's animation seconds. */
    readonly duration?:number
    readonly time?:readonly TimeKey[]
}
type Role=Omit<Performance,'motion'>&{name:string;tracks:Track[]}
type GazeTarget<A extends string>=({to:A;body?:never}&GazePlacement)|(BodyAnchor&{to?:never})
export type Attention<A extends string=string>=GazeTarget<A>&{
    from:A;start:number;end:number
    offset?:Vec3;weight?:number;fadeIn?:number;fadeOut?:number
    /** Steer from the previous contiguous target over this many seconds. */
    transition?:number
}
export type CastIR={version:1;roles:Role[];attention:Attention[];direction?:Direction}
/** Use '$lead' to refer to the actor with the primary timeline and controllers.
 * The authoring names are resolved into integer slots before any animation step. */
export function ensemble<const C extends Readonly<Record<string,Performance>>>(
    roles:C,attention:readonly Attention<NoInfer<keyof C&string>|'$lead'>[]=[],
    direction?:Direction<NoInfer<keyof C&string>|'$lead'>
):CastIR{
    return {version:1,roles:Object.entries(roles).map(([name,{motion,...spec}])=>{
        if(motion&&spec.duration!==undefined)range(motion.duration,0,spec.duration,'actor motion duration')
        return {...spec,name,tracks:[...motion?.tracks??[]]}
    }),attention:[...attention],...(direction===undefined?{}:{direction})}
}
function castIR(cast:CastIR,duration:number,world?:WorldIR,lead?:readonly Track[]):CastIR{
    const bodies=bodyNames(world)
    object(cast,'cast');allowed(cast,['version','roles','attention','direction'],'cast')
    ensure(cast.version===1&&Array.isArray(cast.roles)&&cast.roles.length<=63,'invalid cast')
    const names=new Set(['$lead'])
    const roles=cast.roles.map((actor:Role)=>{
        object(actor,'performer');allowed(actor,['name','skeleton','duration','time','tracks'],'performer')
        ensure(typeof actor.name==='string'&&/^[A-Za-z0-9_-]{1,64}$/.test(actor.name)&&!names.has(actor.name),'invalid or duplicate actor name')
        names.add(actor.name)
        const seconds=actor.duration??duration
        range(seconds,.001,3600,'actor duration')
        const skeleton=checkSkeleton(actor.skeleton,seconds)
        ensure(skeleton.asset!==undefined,'cast members require an asset')
        ensure(Array.isArray(actor.tracks)&&actor.tracks.length<=Object.keys(properties).length,'invalid actor tracks')
        const seen=new Set<string>()
        const tracks=actor.tracks.map((t:Track)=>{
            object(t,'track');allowed(t,['target','keys'],'track')
            ensure(t.target.startsWith('actor.')&&!seen.has(t.target),'expected unique actor tracks')
            seen.add(t.target)
            return canonicalTrack(t,seconds)
        })
        if(actor.time!==undefined)checkTimeMap(actor.time,{scene:duration,local:seconds})
        return {...actor,skeleton,tracks,duration:seconds}
    })
    ensure(Array.isArray(cast.attention)&&cast.attention.length<=4096,'invalid attention count')
    const previous=new Map<string,Attention>()
    const attention=cast.attention.map((c:Attention)=>{
        object(c,'attention')
        allowed(c,['from','body','to','point','offset','space','start','end','weight','fadeIn','fadeOut','transition'],'attention')
        ensure(names.has(c.from)&&(c.body!==undefined?(!('to' in c)&&!('point' in c)):
            (names.has(c.to)&&c.from!==c.to)),'unknown or self gaze target')
        range(c.start,0,duration,'gaze start');range(c.end,0,duration,'gaze end')
        const last=previous.get(c.from)
        ensure(c.end>c.start&&c.start>=(last?.end??0),'overlapping or unordered gaze cues')
        previous.set(c.from,c)
        const weight=c.weight??1,offset=c.offset??[0,0,0] as const
        const point=c.point??'eyes'
        const fadeIn=c.fadeIn??0,fadeOut=c.fadeOut??0
        checkAnchor(c.body!==undefined?{body:c.body,space:c.space,offset}:
            {actor:c.to,point,space:c.space,offset} as Anchor,names,bodies)
        range(weight,0,1,'gaze weight')
        range(fadeIn,0,duration,'gaze fade in');range(fadeOut,0,duration,'gaze fade out')
        ensure(fadeIn+fadeOut<=c.end-c.start+1e-9,'gaze fades exceed interval')
        if(c.transition!==undefined){
            range(c.transition,0,duration,'gaze transition')
            ensure(c.transition>0&&last?.end===c.start&&!last.fadeOut&&!fadeIn&&
                c.transition+fadeOut<=c.end-c.start+1e-9,'gaze transition requires adjacent targets without a fade between them')
        }
        return {...c,...(c.body===undefined?{point}:{}),weight,offset,fadeIn,fadeOut} as Attention
    })
    const result:CastIR={version:1,roles,attention}
    if(cast.direction!==undefined){
        const assist=new Set<string>()
        if(Array.isArray(lead)&&lead.some(t=>t?.target==='actor.reachAssist'))assist.add('$lead')
        for(const role of roles)if(role.tracks.some(t=>t.target==='actor.reachAssist'))assist.add(role.name)
        checkDirection(cast.direction,names,duration,bodies,assist)
        result.direction=cast.direction
    }
    checkRecord(checkCastInput,result as unknown,'cast')
    return result
}

type ActionArgs<K extends Target>=(typeof properties)[K]['role'] extends true ? [actor?:string] : []
function address<K extends Target>(key:K,actor?:string):PropertyAddress {
    const property=propertyId(key)
    if(actor===undefined)return {property}
    ensure(properties[key].role,key+' does not belong to an actor')
    return {property,actor}
}
export function setProperty<K extends Target>(key:K,value:Value<NoInfer<K>>,...args:ActionArgs<K>):BehaviorAction {
    const target=address(key,args[0])
    const v=checkedValue(key,value)
    if(typeof v==='boolean')return {op:'flag',target,value:v}
    if(typeof v==='number')return {op:'scalar',target,value:v}
    return {op:'components',target,value:[...v]}
}
export function restoreProperty<K extends Target>(key:K,...args:ActionArgs<K>):BehaviorAction {
    return {op:'restore',target:address(key,args[0])}
}
export function when(condition:BehaviorCondition,...actions:BehaviorAction[]):BehaviorRule {
    return {when:condition,actions}
}
export function behaviors(...rules:BehaviorRule[]):BehaviorPlan {
    return {version:1,rules}
}

function validateBehaviors(ir:StudioIR,plan:BehaviorPlan){
    checkRecord(checkBehaviorPlan,plan,'behaviors')
    const fields=new Map<number,Target>()
    for(const key of Object.keys(properties) as Target[])fields.set(propertyId(key),key)
    const actors=new Set(['$lead',...(ir.cast?.roles.map(r=>r.name)??[])])
    const markers=new Set(ir.sequence?.markers?.map(m=>m.name))
    for(const [index,rule] of plan.rules.entries()){
        const c=rule.when
        const where='behaviors/rules/'+index
        if(c.marker!==undefined)
            ensure(c.event==='marker'&&markers.has(c.marker),where+' invalid marker')
        ensure(c.owner!=='auto',where+' auto cannot be an event source')
        ensure(c.left===undefined||c.event==='ownership',where+' hand filter needs ownership')
        ensure(c.cancelled===undefined||c.event==='release',where+' cancellation filter needs release')
        if(c.until!==undefined)ensure(c.until>(c.from??0),where+' empty event interval')
        for(const [j,action] of rule.actions.entries()){
            if(action.op==='capture')continue
            const path=where+'/actions/'+j
            const {property,actor}=action.target
            const key=fields.get(property)
            ensure(key!==undefined,path+' unknown property ID '+property)
            if(actor!==undefined)ensure(properties[key].role&&actors.has(actor),path+' invalid actor '+actor)
            if(key==='contact.pressure')ensure(ir.world?.physics.hand?.pressure!==undefined,
                path+' contact.pressure requires a pressure-enabled hand')
            if(action.op!=='restore')checkedValue(key,action.value)
        }
    }
}

export interface StudioIR extends ProgramFormat {
    // The v1 default stage has an implicit stereo pair. Explicit plans carry
    // their own ordered views, with no required global camera array.
    views?:['left','right']
    contract?:ContractVersion|StartupContract|PresentationContract
    presentation?:PresentationPlan
    runtime?:RuntimePlan
    outputs?:OutputPlan
    compute?:ComputePlan
    behaviors?:BehaviorPlan
    // The application SDK and the native loader own these extension schemas.
    cast?:CastIR;world?:WorldIR;shading?:ShaderPlan;sequence?:Sequence&{version?:1};samples?:1|2|4|8
    nodes:GraphNode[];timeline:HandKey[];duration:number;on:Reaction[]
    output:Output;history:number;customStrength:number;tracks?:Track[];skeleton?:SkeletonIR
}
export type SceneSpec=Omit<StudioIR,'format'|'version'|'views'|'tracks'>&{motion?:Motion}
export function scene(spec:SceneSpec):StudioIR {
    const {motion,...rest}=spec
    if(motion)range(motion.duration,0,spec.duration,'motion duration')
    const data:StudioIR=rest.outputs?{...programFormat,...rest}:{...programFormat,views:['left','right'],...rest}
    if(data.presentation!==undefined&&data.contract===undefined)data.contract=presentationContract(data.runtime)
    if(data.runtime!==undefined&&data.contract===undefined)data.contract={...startupContractFormat}
    if((data.outputs||data.compute||data.behaviors)&&data.contract===undefined)data.contract={...contractVersion}
    if(motion&&motion.tracks.length) data.tracks=[...motion.tracks]
    return validate(data)
}
function presentationContract(runtime:RuntimePlan|undefined):PresentationContract {
    return runtime?{...startupContractFormat,...presentationContractFormat}:{...presentationContractFormat}
}
export function withPresentation(program:StudioIR,presentation:PresentationPlan):StudioIR {
    return validate({...program,presentation,contract:presentationContract(program.runtime)})
}
// A preset selected by name must exist even if its settings are currently inactive.
export function withRuntime<const P extends readonly RuntimePreset[]=[]>(
    program:StudioIR,settings:Omit<RuntimePlan,'presets'|'defaultPreset'>&{
        presets?:P;defaultPreset?:NoInfer<P[number]['name']>
    }):StudioIR {
    const {presets,...common}=settings
    const runtime:RuntimePlan=presets?{...common,presets:[...presets]}:common
    return validate({...program,contract:program.presentation?presentationContract(runtime):{...startupContractFormat},runtime})
}
export function validateDocument(ir:StudioIR|ComputeDocument):StudioIR|ComputeDocument {
    return ir?.format===computeDocumentFormat.format?validateComputeDocument(ir):validate(ir)
}
// Published bytes must pass the same closed wire schema as the player.
// Author objects still have reflected invocations until the offline bake.
export function validatePublished(ir:StudioIR|ComputeDocument):StudioIR|ComputeDocument {
    const result=validateDocument(ir)
    if(ir.format!==computeDocumentFormat.format)checkRecord(checkStudioDocument,ir as unknown,'scene')
    return result
}
export function validate(ir:StudioIR):StudioIR {
    object(ir,'scene')
    allowed(ir,['format','version','views','contract','runtime','presentation','outputs','compute','behaviors','nodes','timeline','duration','on','output','history','customStrength','tracks','skeleton','world','shading','sequence','samples','cast'],'scene')
    for(const key of ['world','shading','sequence'] as const) {
        const extension=ir[key]
        if(extension===undefined)continue
        object(extension,key)
        ensure(Object.keys(extension).length>0,key+' requires a nonempty object')
    }
    ensure(ir.format===programFormat.format&&ir.version===programFormat.version,'unknown format or version')
    if(ir.presentation!==undefined){
        checkRecord(checkPresentationContract,ir.contract,'contract')
        ensure((ir.contract.startup===1)===(ir.runtime!==undefined),'presentation startup contract mismatch')
        validatePresentation(ir.presentation)
    }else if(ir.runtime!==undefined)checkRecord(checkStartupContract,ir.contract,'contract')
    else if(ir.contract!==undefined)checkRecord(checkContractVersion,ir.contract,'contract')
    if(ir.runtime!==undefined){
        checkRecord(checkRuntimePlan,ir.runtime,'runtime')
        const {presets,defaultPreset}=ir.runtime
        const names=new Set<string>()
        for(const [i,preset] of (presets??[]).entries()){
            ensure(!names.has(preset.name),'runtime/presets/'+i+'/name duplicated')
            names.add(preset.name)
        }
        ensure(defaultPreset===undefined||names.has(defaultPreset),'runtime/defaultPreset is unknown')
    }
    if(ir.outputs!==undefined){
        checkRecord(checkOutputPlan,ir.outputs,'outputs')
        checkMaterials(ir.outputs,ir.world)
    }
    if(ir.compute!==undefined){
        validateCompute(ir.compute,ir.outputs??null)
        ensure(ir.compute.draws?.length||ir.compute.palette,'Scene compute needs a graphics consumer')
        if(ir.compute.palette){
            const actors=['$lead',...(ir.cast?.roles.map(role=>role.name)??[])]
            ensure(ir.compute.palette.actors.length===actors.length&&
                ir.compute.palette.actors.every((a,i)=>a.actor===actors[i]),'Skin palette needs each actor in cast order')
        }
        ensure(!ir.compute.readbacks?.length,'Readback exports require a standalone compute program')
    }
    if(ir.views!==undefined||!ir.outputs)
        ensure(Array.isArray(ir.views)&&ir.views.length===2&&ir.views[0]==='left'&&ir.views[1]==='right','expected left and right views')
    range(ir.duration,.001,3600,'duration')
    if(ir.world)checkWorld(ir.world,ir.duration,ir.sequence?.time?.at(-1)?.at??ir.duration)
    range(ir.history,0,.95,'history')
    range(ir.customStrength,0,2,'customStrength')
    const nodes=checkGraph(ir.nodes,ir.shading?.filters)
    let hasFinish=nodes.some(n=>n.op==='custom')
    for(const pipeline of ir.outputs?.pipelines??[])if(pipeline.nodes){
        const local=checkGraph(pipeline.nodes,ir.shading?.filters)
        hasFinish ||= local.some(n=>n.op==='custom')
    }
    if(ir.samples!==undefined&&!([1,2,4,8] as number[]).includes(ir.samples))throw new Error('Invalid MSAA sample count')
    if(ir.sequence){
        const s=schedule(ir.sequence)
        const reaction=s.support?.reaction
        if(typeof reaction==='object')checkDriveReaction(ir.world,reaction.drives)
        else if(reaction&&reaction!=='contact')
            ensure(ir.world?.physics.hand!==undefined,'Measured support reaction requires a physical hand')
        const end=s.time?.[s.time.length-1]?.at??ir.duration
        if(s.time?.some(k=>k.animation>ir.duration+.0001)||s.markers?.some(k=>k.at>end+.00001))
            throw new Error('Out-of-bounds animation or marker')
    }
    if(ir.shading){
        checkShader(ir.shading,ir.duration)
        if(ir.shading.programs?.finish&&!hasFinish)throw new Error('A finish program needs a custom graph stage')
    }
    ensure(Array.isArray(ir.timeline)&&ir.timeline.length>=1&&ir.timeline.length<=4096,'expected 1..4096 hand keys')
    let prev=-1
    for(const [i,key] of ir.timeline.entries()){
        checkRecord(checkHandKey,key,'timeline/'+i)
        range(key.t,0,ir.duration,'hand time')
        ensure(Math.fround(key.t)>prev&&(prev>=0||key.t===0),'hand keys must start at zero and increase strictly')
        prev=Math.fround(key.t)
    }
    ensure(Array.isArray(ir.on)&&ir.on.length<=limits.maxReactions,'too many reactions')
    for(const [i,action] of ir.on.entries())checkRecord(checkReaction,action,'on/'+i)
    const out=ir.output
    checkRecord(checkOutput,out,'output')
    ensure(out.exr||out.preview||out.dng,'select at least one capture format')
    range(out.blackLevel,0,2**out.bits-2,'black level')
    const result={...ir,nodes}
    if(ir.cast!==undefined)result.cast=castIR(ir.cast,ir.duration,ir.world,ir.tracks)
    if(ir.behaviors!==undefined)validateBehaviors(result,ir.behaviors)
    if(ir.skeleton!==undefined)result.skeleton=checkSkeleton(ir.skeleton,ir.duration)
    if(ir.tracks!==undefined) {
        ensure(Array.isArray(ir.tracks)&&ir.tracks.length<=Object.keys(properties).length,'invalid track count')
        const known=new Set<string>()
        result.tracks=ir.tracks.map(track=>{
            if(track?.target==='contact.pressure')ensure(ir.world?.physics.hand?.pressure!==undefined,
                'contact.pressure requires a pressure-enabled hand')
            object(track,'track')
            allowed(track,['target','keys'],'track')
            ensure(!known.has(track.target),'duplicate track '+track.target)
            known.add(track.target)
            return canonicalTrack(track,ir.duration)
        })
    }
    return result
}
