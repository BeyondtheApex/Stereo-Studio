// Public authoring layer. Only generated data records cross the process boundary.
// One scalar/vector field maps to StructuredBuffer<T>. Records with several
// fields follow std430. Values are encoded as exact 32-bit words, including
// zero padding, before they leave the offline compiler.
import {atDeclaration,declared} from './locations.js'
import type {
    BufferAccess,BufferCopy,BufferField,BufferFill,BufferKind,BufferLife,ComputeOutput,
    PublicationPort,PresentationPlan,TemporalKernel,TextureSpec,TextureView,TextureRegion,ImageTransfer,TextureClear,
    TextureTransfer,TexelFormat,PixelRegion,SphereVisibility,
    BufferRegion,BufferScalar,BufferSpec,ComputeDocument,ComputeGrid,
    ComputePlan,ComputeStep,PaletteActor,DrawArguments,GridSize,StoragePort,SurfaceDraw,OutputPlan,RenderPipeline,LogicalView,
} from './generated/wire.js'
import {texels} from './generated/texels.js'
export {sources} from './generated/sources.js'
export type {PublicationPort} from './generated/wire.js'
import {skinMatrix,surfaceVertex} from './generated/geometry.js'
export {skinMatrix,surfaceVertex}
import {checkComputeDocument,checkComputePlan,checkPresentationPlan} from './generated/checks.cjs'
import {checkRecord} from './record.js'
import {computeDocumentFormat,computePlanFormat,contractVersion} from './generated/properties.js'

type Word = BufferScalar | `${BufferScalar}${2|4}`
export type BufferLayout = Word | Readonly<Record<string,Word>>
type FieldValue<W> = W extends `${BufferScalar}2` ? readonly [number,number]
    : W extends `${BufferScalar}4` ? readonly [number,number,number,number] : number
export type BufferElement<L extends BufferLayout> = L extends Word ? FieldValue<L>
    : {readonly [F in keyof L]:FieldValue<L[F]>}
declare const elementType: unique symbol
export type GpuBuffer<L extends BufferLayout=BufferLayout> = BufferSpec & {readonly [elementType]?:L}
type View = BufferSpec | BufferRegion
type Dimensions = number | readonly [number,number,number]
type Input<L extends BufferLayout> = {
    element:L; capacity:number; length?:number; kind?:BufferKind; life?:BufferLife
    initial?:ReadonlyArray<BufferElement<NoInfer<L>>>
}
function requireValue(condition:unknown,message:string):asserts condition {
    if(!condition)throw new Error(message)
}
function identifier(name:string) {
    requireValue(/^[a-zA-Z][a-zA-Z0-9_]{0,95}$/.test(name),'Invalid GPU identifier '+name)
    return name
}
function u32(n:number,label:string) {
    requireValue(Number.isInteger(n)&&n>=0&&n<=0xffffffff,label+' outside uint32')
    return n
}
function align(value:number,bytes:number){return Math.ceil(value/bytes)*bytes}
export function floatWord(value:number):number {
    requireValue(Number.isFinite(Math.fround(value)),'Non-finite float32')
    return new Uint32Array(new Float32Array([value]).buffer)[0]!
}
function encode(data:Uint32Array,floats:Float32Array,index:number,scalar:BufferScalar,n:number) {
    if(scalar==='float'){
        requireValue(typeof n==='number'&&Number.isFinite(Math.fround(n)),'Invalid float32')
        floats[index]=n
    }else if(scalar==='uint')data[index]=u32(n,'buffer value')
    else{
        requireValue(Number.isInteger(n)&&n>=-2147483648&&n<=2147483647,'Invalid int32')
        data[index]=n
    }
}
function layoutOf(element:BufferLayout) {
    const members=typeof element==='string'?{value:element}:element
    let stride=0,largest=4
    const fields:BufferField[]=Object.entries(members).map(([key,type])=>{
        const parsed=/^(uint|int|float)(2|4)?$/.exec(type)
        requireValue(parsed,'Invalid GPU field '+key)
        const lanes=Number(parsed[2]??1) as 1|2|4
        const offset=align(stride,lanes*4)
        largest=Math.max(largest,lanes*4)
        stride=offset+lanes*4
        return {name:identifier(key),scalar:parsed[1] as BufferScalar,lanes,offset}
    })
    requireValue(fields.length>0&&fields.length<=64,'Expected 1..64 GPU fields')
    return {fields,stride:align(stride,largest)}
}
export function buffer<const L extends BufferLayout>(name:string,spec:Input<L>):GpuBuffer<L> {
    const {element,capacity,length=capacity,initial,kind='structured',life='transient'}=spec
    const {fields,stride}=layoutOf(element)
    requireValue(u32(capacity,name)>0&&u32(length,name)<=capacity,'Invalid buffer length '+name)
    u32(capacity*stride,name+' allocation')
    const result:BufferSpec={name:identifier(name),kind,life,fields,stride,capacity,length}
    if(kind!=='structured'&&kind!=='vertex')requireValue(element==='uint',kind+' requires uint elements')
    if(initial!==undefined){
        requireValue(initial.length>0&&initial.length<=capacity&&initial.length*stride<=16777216,
            name+' initial data exceeds capacity or inline budget')
        const words=new Uint32Array(initial.length*stride/4), floats=new Float32Array(words.buffer)
        initial.forEach((record,i)=>{
            for(const f of fields){
                const v=typeof element==='string'?record:(record as Record<string,unknown>)[f.name]
                const values=Array.isArray(v)?v:[v]
                requireValue(values.length===f.lanes,name+' invalid '+f.name+' lane count')
                for(let j=0;j<f.lanes;++j)encode(words,floats,(i*stride+f.offset)/4+j,f.scalar,values[j])
            }
        })
        result.words=Array.from(words)
    }
    return result
}
export function bytes(resource:BufferSpec,offset=0,size=resource.stride*resource.capacity-offset):BufferRegion {
    requireValue(u32(offset,'offset')%4===0&&u32(size,'bytes')%4===0&&size>0&&offset+size<=resource.stride*resource.capacity,
        resource.name+' invalid byte range')
    return {resource:resource.name,offset,bytes:size}
}
// Texture descriptors and copy rectangles are separate views of one allocation.
// A shader view always addresses a whole mip of its selected layers.
type Area = TextureSpec | TextureView
type Box = Area | TextureRegion
type TextureInput = Pick<TextureSpec,'format'|'width'|'height'> &
    Partial<Omit<TextureSpec,'name'|'format'|'width'|'height'|'words'|'blob'|'life'>> &
    {life?:Exclude<BufferLife,'external'>;words?:readonly number[]}
export function image<const F extends TexelFormat>(name:string,spec:TextureInput&{format:F}):TextureSpec&{format:F} {
    const {width,height,format,color='data',mips=1,layers=1,samples=1,life='transient',words}=spec
    const result={name:identifier(name),format,color,width,height,layers,mips,samples,life,
        words:words?.map(n=>u32(n,name+' word'))}
    validateImage(result)
    return result
}
function seedWords(r:BufferSpec|TextureSpec) {
    if(!r.blob)return r.words?.length??0
    requireValue(!r.words&&/^[0-9a-f]{64}$/.test(r.blob.sha256),r.name+' invalid or ambiguous initial data')
    return r.blob.wordCount
}
function validateImage(im:TextureSpec) {
    const {width,height,layers,samples,mips,color,life,format,name}=im
    const count=seedWords(im)
    const texel=texels[format]
    requireValue(u32(width,name)>0&&u32(height,name)>0&&u32(layers,name)>0&&u32(mips,name)>0&&
        mips<=32-Math.clz32(Math.max(width,height))&&(samples===1||mips===1),name+' invalid image shape')
    requireValue(color==='data'||texel.lanes===4,name+' linear-srgb needs color channels')
    requireValue(life!=='external',name+' requires a native producer')
    requireValue(life!=='static'||(count>0&&mips===1),name+' static image needs a complete upload')
    if(count)requireValue(samples===1&&count<=4194304&&count*4===width*height*layers*texel.bytes,
        name+' expected a complete base mip in raw words')
}
declare const imageFormat: unique symbol
type ImageType<F extends TexelFormat>={readonly [imageFormat]?:(typeof texels)[F]['spelling']}
export function imageView<const T extends TextureSpec>(im:T,options:Partial<Omit<TextureView,'resource'>>={}):TextureView&ImageType<T['format']> {
    const {mip=0,firstLayer=0,layers=im.layers-firstLayer}=options
    requireValue(u32(mip,'mip')<im.mips&&u32(firstLayer,'firstLayer')<im.layers&&
        u32(layers,'layers')>0&&firstLayer+layers<=im.layers,im.name+' invalid image view')
    return {resource:im.name,mip,firstLayer,layers}
}
const viewOf=(a:Area):TextureView=>'format' in a?imageView(a):a
export const pixels=(a:Area,pixels?:PixelRegion):TextureRegion=>({view:viewOf(a),pixels})
const boxOf=(a:Box):TextureRegion=>'view' in a?a:pixels(a)
export const clearImage=(name:string,target:Area,after?:string[]):TextureClear=>
    ({op:'clearImage',name,target:viewOf(target),after})
export const transferImage=(name:string,source:Box,target:Box,mode:ImageTransfer='copy',after?:string[]):TextureTransfer=>
    ({op:'transferImage',name,source:boxOf(source),target:boxOf(target),mode,after})
export const readImage=(name:string,source:Box):ComputeOutput=>({name,image:boxOf(source)})
function checkImage(images:Map<string,TextureSpec>,n:string,view:TextureView,writing=false) {
    const im=images.get(view.resource)
    requireValue(im,n+' unknown image '+view.resource)
    imageView(im,view)
    requireValue(!writing||im.life!=='static',n+' cannot overwrite static image '+im.name)
    return im
}
function checkBox(images:Map<string,TextureSpec>,n:string,r:TextureRegion,writing=false) {
    const im=checkImage(images,n,r.view,writing)
    const w=Math.max(1,im.width>>>r.view.mip),h=Math.max(1,im.height>>>r.view.mip)
    const {x,y,width,height}=r.pixels??{x:0,y:0,width:w,height:h}
    requireValue(x+width<=w&&y+height<=h,n+' image rectangle exceeds '+im.name)
    return {im,width,height}
}
function checkTransfer(images:Map<string,TextureSpec>,step:TextureTransfer) {
    const {source,target,mode,name}=step
    const a=checkBox(images,name,source),b=checkBox(images,name,target,true)
    requireValue(a.im.color===b.im.color&&source.view.layers===target.view.layers,name+' incompatible layers or color')
    if(mode==='copy'||mode==='resolve'){
        requireValue(a.im.format===b.im.format&&a.width===b.width&&a.height===b.height,
            name+' image transfer shape or format mismatch')
        requireValue(mode==='copy'?a.im.samples===b.im.samples:a.im.samples>1&&b.im.samples===1,
            name+' image transfer sample count mismatch')
    }else{
        const x=texels[a.im.format].type,y=texels[b.im.format].type
        requireValue(a.im.samples===1&&b.im.samples===1&&
            (x.startsWith('float')?y.startsWith('float'):mode==='nearest'&&x===y),
            name+' unsupported image filter or scalar conversion')
    }
}
const region=(view:View):BufferRegion=>'capacity' in view?bytes(view):view
// A port has one source from the generated storage contract. Scene inputs
// never become writable, including when callers spread a returned object.
type PortKey=Exclude<keyof StoragePort,'name'|'access'>
type Source<K extends PortKey>={access:K extends 'region'|'image'?BufferAccess:'read'}&
    Required<Pick<StoragePort,K>>&Partial<Record<Exclude<PortKey,K>,never>>
type Port={[K in PortKey]:Source<K>}[PortKey]
type ProjectionPort=Source<'view'>
type Rig=Pick<RenderPipeline,'name'>&{views:readonly Pick<LogicalView,'name'>[]}
export function viewInput<const P extends Rig>(pipeline:P,view:NoInfer<P['views'][number]['name']>):ProjectionPort
export function viewInput(pipeline:string,view:string):ProjectionPort
export function viewInput(pipeline:string|Rig,view:string):ProjectionPort {
    return {access:'read',view:{pipeline:typeof pipeline==='string'?pipeline:pipeline.name,view}}
}
function checkSource(n:string,p:StoragePort){
    const inputs=[p.image,p.region,p.view,p.publication].filter(v=>v!==undefined)
    requireValue(inputs.length===1,n+' expected a single source for '+p.name)
    requireValue(!p.view||p.access==='read',n+' invalid view port '+p.name)
    if(p.publication){
        const accepts=(name:string)=>/^[a-zA-Z][a-zA-Z0-9_.-]{0,95}$/.test(name)
        const stride=p.publication.stride
        requireValue(stride===undefined||(u32(stride,n)>=4&&stride%4===0),n+' invalid publication stride')
        requireValue(p.access==='read'&&accepts(p.publication.source)&&accepts(p.publication.format),
            n+' invalid publication '+p.name)
    }
}
// Read a complete descriptor with a logical subrange. Count and address
// are supplied per publication, independently of allocated capacity.
export function resourceInput<const T extends PublicationPort>(source:T):Source<'publication'>&{publication:T}{
    return {access:'read',publication:source}
}
// Retain inferred image formats and record types through read/write. Raw
// byte ranges and explicit untyped views still get the full offline check.
type PortOf<V extends View|Area>=V extends TextureSpec?Source<'image'>&ImageType<V['format']>
    :V extends TextureView?Source<'image'>&Pick<V,keyof V & typeof imageFormat>
    :Source<'region'>&Pick<V,keyof V & typeof elementType>
function port<const A extends BufferAccess,V extends View|Area>(access:A,view:V):PortOf<V>&{access:A}
function port(access:BufferAccess,view:View|Area):Source<'region'>|Source<'image'> {
    return 'format' in view||'mip' in view?{access,image:viewOf(view)}:{access,region:region(view)}
}
export const read=<V extends View|Area>(view:V)=>port('read',view)
export const write=<V extends View|Area>(view:V)=>port('write',view)
export const update=<V extends View|Area>(view:V)=>port('update',view)
const size=(n:Dimensions):GridSize=>typeof n==='number'?{x:n,y:1,z:1}:{x:n[0],y:n[1],z:n[2]}
type Grid<M extends ComputeGrid['mode']>=Extract<ComputeGrid,{mode:M}>
export const elements=(n:number|BufferSpec):Grid<'elements'>=>({mode:'elements',count:typeof n==='number'?n:n.length})
export const groups=(n:Dimensions):Grid<'groups'>=>({mode:'groups',groups:size(n)})
export function indirect(args:BufferSpec,options:{checked:BufferSpec;maxGroups:Dimensions;offset?:number}):Grid<'indirect'> {
    return {mode:'indirect',args:bytes(args,options.offset??0,12),checked:options.checked.name,
        maxGroups:size(options.maxGroups)}
}
export const fill=(name:string,target:View,value=0,after?:string[]):BufferFill=>
    ({op:'fill',name,target:region(target),value,after})
export const copy=(name:string,source:View,target:View,after?:string[]):BufferCopy=>
    ({op:'copy',name,source:region(source),target:region(target),after})
export const readback=(name:string,source:View):ComputeOutput=>({name,source:region(source)})

// Compile the Vulkan clip inequalities -w<=x,y<=w, 0<=z<=w to inward
// world-space planes. Mask bit i always refers to input i, even if the
// physical grouping or lane order changes. No CPU frustum upload.
export function viewPlanes(name:string,views:readonly ProjectionPort[]){
    requireValue(views.length>0&&views.length<=32,name+' expects 1..32 view inputs')
    const planes=buffer(name+'Planes',{element:'float4',capacity:6*views.length})
    const inputs=Object.fromEntries(views.map((v,i)=>['camera'+i,v] as const))
    const step=kernel(name,{grid:groups(1),ports:{...inputs,frusta:write(planes)},
        program:{file:'studio:authoring/kernels/viewPlanes.slang',defines:{VIEW_COUNT:views.length}}})
    return {planes,step}
}
// The declaration owns logical scratch buffers. The native graph reuses
// its visibility kernels for testing, prefix accumulation and stable scatter.
export function visibility(name:string,spec:{
    spheres:GpuBuffer<'float4'>; planes:GpuBuffer<'float4'>
    count?:number; capacity?:number; vertices:number; firstVertex?:number; radius?:number; after?:string[]
}){
    const {spheres,planes,count=spheres.length,capacity=Math.max(1,count),vertices,firstVertex=0,radius,after}=spec
    const n=Math.max(1,u32(count,name+' count'))
    requireValue(planes.length>0&&planes.length%6===0&&planes.length<=192,
        name+' needs six planes for each of 1..32 views')
    requireValue(vertices>0&&u32(firstVertex,name)+u32(vertices,name)<=0xffffffff,
        name+' invalid visibility vertex count')
    if(radius!==undefined)requireValue(Number.isFinite(Math.fround(radius))&&radius>=0,
        name+' invalid uniform sphere radius')
    const masks=buffer(name+'Masks',{element:'uint',capacity:n})
    const blocks=buffer(name+'Blocks',{element:'uint4',capacity:Math.ceil(n/64)})
    const visible=buffer(name+'Visible',{element:'uint2',capacity})
    const command=buffer(name+'Command',{element:'uint',capacity:4,kind:'draw'})
    const status=buffer(name+'Status',{element:'uint',capacity:1})
    const step:SphereVisibility={op:'visibility',name:identifier(name),count,vertices,firstVertex,radius,after,
        spheres:bytes(spheres,0,n*16),planes:bytes(planes,0,planes.length*16),masks:bytes(masks),
        blocks:bytes(blocks),visible:bytes(visible),command:bytes(command),status:bytes(status)}
    return {step,buffers:[masks,blocks,visible,command,status],masks,blocks,visible,command,status}
}

export type DrawBatchOptions = {
    maximum:number; stride?:number; offset?:number
    count?:{source:View; checked:BufferSpec}
}
export function drawArguments(source:BufferSpec,checked:BufferSpec,options:number|DrawBatchOptions=0):DrawArguments {
    const indexed=source.kind==='drawIndexed'
    requireValue(indexed||source.kind==='draw',source.name+' requires a draw command')
    const size=indexed?20:16
    if(typeof options==='number')return {source:bytes(source,options,size),checked:checked.name}
    const {maximum,stride=size,offset=0,count}=options
    requireValue(u32(maximum,'maximum')>0&&u32(stride,'stride')>=size&&stride%4===0,
        source.name+' invalid batch size or stride')
    const span=(maximum-1)*stride+size
    requireValue(span<=0xffffffff&&maximum*24<=0xffffffff,source.name+' command range overflow')
    return {source:bytes(source,offset,span),checked:checked.name,
        batch:{maximum,stride,count:count&&{source:region(count.source),checked:count.checked.name}}}
}
export function surfaceDraw(name:string,vertices:GpuBuffer<typeof surfaceVertex>,options:{
    first?:number; count?:number; indices?:View; indirect?:DrawArguments
}={}):SurfaceDraw {
    const first=options.first??0,count=options.count??(vertices.length-first)
    return {name,vertices:bytes(vertices,u32(first,name)*vertices.stride,u32(count,name)*vertices.stride),
        indices:options.indices&&region(options.indices),indirect:options.indirect}
}

// The offline compiler resolves a standalone Slang module. Only integer
// specialization constants cross this boundary. Resource order, workgroup
// shape and the parameter layout come from the selected entry's reflection.
type ReflectedField={name:string;offset:number;type:Word}
type Binding={
    kind:'texture2D'|'structuredBuffer'|'byteAddressBuffer';access:'read'|'readWrite'
    format?:string;array?:boolean;element?:Word;fields?:readonly ReflectedField[]
}
type ReflectedPort=Binding&{name:string}
type BindingMap=Readonly<Record<string,Binding>>
export type ComputeModule={
    file:`${string}.slang`|`asset:${string}`
    entry?:string
    defines?:Readonly<Record<string,number>>
    threads?:GridSize
    elements?:boolean
    bindings?:BindingMap
    parameters?:readonly string[]
    streams?:readonly string[]
}
type ParamMap=Readonly<Record<string,number>>
type ElementFor<B extends Binding>=B extends {fields:infer F extends readonly ReflectedField[]}
    ?{[K in F[number] as K['name']]:K['type']}:B['element']
type SourceFor<B extends Binding>=B extends {kind:'texture2D'}?Source<'image'>&{readonly [imageFormat]?:B['format']}
    :B extends {kind:'byteAddressBuffer'}?Source<'region'>|Source<'publication'>
    :(Source<'region'>&{readonly [elementType]?:ElementFor<B>})|(B extends {element:'float4'}?ProjectionPort:never)
type PortFor<B extends Binding>=SourceFor<B>&{access:B['access'] extends 'read'?'read':'write'|'update'}
type PortsFor<T extends ComputeModule>=T extends {bindings:infer B extends BindingMap}
    ?{[K in keyof B]:PortFor<B[K]>}:Record<string,Port>
type GridFor<T extends ComputeModule>=T extends {elements:true}?Grid<'elements'>
    :T extends {elements:false}?Grid<'groups'|'indirect'>:ComputeGrid
type ParamsFor<T extends ComputeModule>=T extends {parameters:infer P extends readonly string[]}
    ?P extends readonly []?{params?:never}:{params:Record<P[number],number>}
    :{params?:ParamMap}
type KernelSource={
    op:'kernel';name:string;program:ComputeModule;grid:ComputeGrid
    ports:Record<string,Port>;params?:ParamMap;after?:string[]
}
export function kernel<const T extends ComputeModule>(name:string,spec:{
    program:T&{streams?:never};grid:GridFor<NoInfer<T>>;ports:PortsFor<NoInfer<T>>;after?:string[]
}&ParamsFor<NoInfer<T>>):KernelSource {
    return declared({op:'kernel' as const,name,program:spec.program,grid:spec.grid,ports:spec.ports,params:spec.params,after:spec.after})
}

type ModuleInfo={
    entry:string;module:string;threads:GridSize;words:string[];elements:boolean;ports:ReflectedPort[]
    bindings?:BindingMap;parameters:string[];streams?:string[]
}
function resolveModule(name:string,program:ComputeModule,temporal=false){
    const compile=Reflect.get(globalThis,Symbol.for('studio.computeCompiler')) as
        ((name:string,program:ComputeModule,temporal:boolean)=>ModuleInfo)|undefined
    requireValue(compile,'Run Slang authoring through authoring/build.mjs')
    const info=compile(name,program,temporal)
    for(const key of ['threads','elements','bindings','parameters','streams'] as const){
        if(program[key]===undefined)continue
        requireValue(JSON.stringify(info[key])===JSON.stringify(program[key]),
            name+' stale '+key+' for '+program.file+' / '+info.entry+'; regenerate the Slang bindings')
    }
    return info
}
function matchNames(scope:string,spec:object,names:readonly string[]){
    for(const key of names)requireValue(Object.hasOwn(spec,key),scope+' missing '+key)
    for(const key of Object.keys(spec))requireValue(names.includes(key),scope+' unknown '+key)
}
function argumentsFor(name:string,keys:readonly string[],params:ParamMap={}){
    matchNames(name+' parameter',params,keys)
    return keys.length?keys.map(p=>u32(params[p]!,name+'.'+p)):undefined
}

// A fused, one-dimensional producer. Native code chooses completed sample
// pairs. The shader owns the per-stream math and the guarded row dispatch.
export type TemporalInput = Omit<PublicationPort,'stride'> & {readonly headerRecords?:number}
type StreamsFor<T extends ComputeModule>=T extends {streams:infer S extends readonly string[]}
    ?Record<S[number],TemporalInput>:Record<string,TemporalInput>
export function validatePresentation(plan:PresentationPlan):PresentationPlan {
    checkRecord(checkPresentationPlan,plan,'presentation')
    const k=plan.transform
    if(!k)return plan
    identifier(k.entry)
    requireValue(/^[a-f0-9]{64}$/.test(k.module),'Invalid transform module digest')
    const names=new Set<string>(),sources=new Set<string>()
    for(const s of k.streams){
        checkSource(k.name,{name:identifier(s.name),...resourceInput({source:s.source,format:s.format})})
        requireValue(!names.has(s.name)&&!sources.has(s.source),k.name+' duplicate temporal stream '+s.name)
        names.add(s.name)
        sources.add(s.source)
    }
    requireValue(k.streams.length+(k.params?.length??0)+1<=32,k.name+' temporal push constants exceed 128 bytes')
    return plan
}
export function temporalKernel<const T extends ComputeModule>(spec:{
    name:string;program:T&{bindings?:never};streams:StreamsFor<NoInfer<T>>
}&ParamsFor<NoInfer<T>>):TemporalKernel{
    const {name,streams,program}=spec
    const {entry,module,threads,streams:names,parameters}=resolveModule(name,program,true)
    requireValue(names&&threads.y===1&&threads.z===1&&threads.x<=1024,name+' invalid temporal workgroup')
    matchNames(name+' stream',streams,names)
    const fields=names.map(key=>{
        const s=streams[key]!
        return {name:identifier(key),source:s.source,format:s.format,headerRecords:s.headerRecords}
    })
    const result:TemporalKernel={name,entry,threads:threads.x,streams:fields,module,
        params:argumentsFor(name,parameters,spec.params)}
    validatePresentation({transform:result})
    return result
}
type Step=KernelSource|BufferFill|BufferCopy|TextureClear|TextureTransfer|SphereVisibility

function checkBinding(scope:string,p:StoragePort,slot:ReflectedPort,
                      resources:Map<string,BufferSpec>,images:Map<string,TextureSpec>){
    checkSource(scope,p)
    const n=scope+' port '+p.name
    requireValue((p.access==='read')===(slot.access==='read'),n+' access mismatch')
    if(p.image){
        const im=checkImage(images,scope,p.image,p.access!=='read')
        const texel=texels[im.format]
        requireValue(im.samples===1&&slot.kind==='texture2D'&&slot.array===(p.image.layers>1)&&
            slot.format===texel.spelling&&slot.element===texel.type,n+' image layout mismatch')
        return
    }
    if(p.view){
        requireValue(slot.kind==='structuredBuffer'&&slot.element==='float4',n+' expected projection columns')
        return
    }
    if(p.publication){
        requireValue(slot.kind==='byteAddressBuffer',n+' expected a byte view')
        return
    }
    requireValue(p.region,n+' missing source')
    const ref=resources.get(p.region.resource)
    requireValue(ref,n+' unknown buffer '+p.region.resource)
    if(ref.kind==='bytes'){
        requireValue(slot.kind==='byteAddressBuffer',n+' expected a byte buffer')
        return
    }
    const type=(f:BufferField)=>f.scalar+(f.lanes===1?'':f.lanes)
    requireValue(slot.kind==='structuredBuffer',n+' expected a structured buffer')
    if(ref.fields.length===1){
        requireValue(slot.element===type(ref.fields[0]!),n+' element type mismatch')
    }else{
        requireValue(slot.fields?.length===ref.fields.length&&ref.fields.every((field,i)=>{
            const actual=slot.fields![i]!
            return field.name===actual.name&&field.offset===actual.offset&&type(field)===actual.type
        }),n+' record layout mismatch')
    }
}
function compileStep(step:Step,resources:Map<string,BufferSpec>,images:Map<string,TextureSpec>):ComputeStep {
    if(step.op!=='kernel')return step
    const {name,after,program,grid}=step
    const shape=resolveModule(name,program)
    const {entry,module,threads,parameters}=shape
    const scope=name+' ('+program.file+' / '+entry+')'
    const byElement=grid.mode==='elements'
    requireValue(shape.elements===byElement,scope+' elements() requires the SDK elementGuard.slangh')
    matchNames(scope+' port',step.ports,shape.ports.map(slot=>slot.name))
    const ports:StoragePort[]=shape.ports.map(slot=>{
        const p={name:slot.name,...step.ports[slot.name]!}
        checkBinding(scope,p,slot,resources,images)
        return p
    })
    const constants=ports.flatMap((p,i)=>p.publication?
        ['Offset','Stride','Count','Status'].map(field=>'studioInput'+i+field):[])
    const expected=[...(byElement?['count']:[]),...parameters,...constants]
    requireValue(expected.length===shape.words.length&&expected.every((word,i)=>shape.words[i]===word),
        scope+' published parameter order mismatch')
    return {name,op:'kernel',entry,ports,threads,grid,params:argumentsFor(scope,parameters,step.params),after,module}
}
function unique<T extends {name:string}>(items:readonly T[],label:string):Map<string,T>{
    const result=new Map<string,T>()
    for(const item of items){
        identifier(item.name)
        requireValue(!result.has(item.name),'Duplicate '+label+' '+item.name)
        result.set(item.name,item)
    }
    return result
}
// The only write to the exported slot must cover every matrix by
// construction. Arbitrary Slang remains trusted to write its declared rows.
export function paletteOutput(source:GpuBuffer<typeof skinMatrix>,actors:readonly PaletteActor[]){
    return {source:bytes(source),actors:[...actors]}
}
function validatePalette(plan:ComputePlan,buffers:ReadonlyMap<string,BufferSpec>){
    if(!plan.palette)return
    const {source,actors}=plan.palette,b=buffers.get(source.resource)
    const layout=layoutOf(skinMatrix)
    requireValue(b&&b.kind==='structured'&&b.life==='slot'&&!seedWords(b)&&
        b.stride===layout.stride&&b.fields.length===layout.fields.length&&b.fields.every((f,i)=>{
            const l=layout.fields[i]!
            return f.name===l.name&&f.offset===l.offset&&f.scalar===l.scalar&&f.lanes===l.lanes
        }),'Expected a slot of skin matrices')
    requireValue(!source.offset&&source.bytes===b.stride*b.capacity&&b.length===b.capacity&&
        actors.reduce((sum,v)=>sum+v.joints,0)===b.length,'Invalid skin palette range')
    requireValue(new Set(actors.map(v=>v.actor)).size===actors.length,'Duplicate palette actor')
    for(const a of actors){
        const slots=new Set<number>()
        for(const v of a.anchors??[]){
            requireValue(v.index<a.joints&&!slots.has(v.index)&&v.pivot.every(Number.isFinite),'Invalid skin anchor')
            slots.add(v.index)
        }
    }
    let writers=0
    for(const step of plan.steps){
        if(step.op==='fill'||step.op==='copy')requireValue(step.target.resource!==b.name,'Unexpected palette transfer')
        if(step.op!=='kernel')continue
        for(const p of step.ports)if(p.region?.resource===b.name&&p.access!=='read'){
            requireValue(p.access==='write'&&step.grid.mode==='elements'&&step.grid.count===b.length&&
                !p.region.offset&&p.region.bytes===source.bytes,'Incomplete skin palette writer')
            ++writers
        }
    }
    requireValue(writers===1,'Skin palette needs one complete writer')
}
export function validateCompute(plan:ComputePlan,outputs?:OutputPlan|null):ComputePlan {
    checkRecord(checkComputePlan,plan,'compute')
    const buffers=unique(plan.buffers,'buffer')
    const images=unique(plan.images??[],'image')
    requireValue(images.size+buffers.size>0,'Missing compute resources')
    for(const im of images.values()){
        requireValue(!buffers.has(im.name),'Duplicate resource '+im.name)
        validateImage(im)
    }
    const steps=unique(plan.steps,'node')
    unique(plan.readbacks??[],'output')
    for(const b of plan.buffers){
        requireValue(b.length<=b.capacity&&b.stride%4===0&&b.capacity*b.stride<=0xffffffff,
            b.name+' invalid stride, length or capacity')
        unique(b.fields,'field')
        let width=0,largest=4
        for(const f of b.fields){
            requireValue(f.offset===align(width,f.lanes*4),b.name+' bad field offset '+f.name)
            largest=Math.max(largest,f.lanes*4)
            width=f.offset+f.lanes*4
        }
        requireValue(b.stride===align(width,largest),b.name+' layout stride mismatch')
        if(b.kind!=='structured'&&b.kind!=='vertex')
            requireValue(b.stride===4&&b.fields[0]!.scalar==='uint',b.name+' requires uint')
        const seedBytes=seedWords(b)*4
        if(b.life==='static')requireValue(seedBytes===b.capacity*b.stride,
            b.name+' requires complete static initial data')
        if(seedBytes)requireValue(seedBytes%b.stride===0&&seedBytes<=b.capacity*b.stride,
            b.name+' invalid initial data')
    }
    const checkRegion=(n:string,r:BufferRegion,storage=false)=>{
        const b=buffers.get(r.resource)
        requireValue(b,n+' unknown buffer '+r.resource)
        const unit=storage?b.stride:4
        requireValue(r.offset%unit===0&&r.bytes%unit===0&&r.offset+r.bytes<=b.stride*b.capacity,
            n+' invalid range '+b.name)
        return b
    }
    for(const step of plan.steps)atDeclaration(step,'compute '+step.name,()=>{
        const n=step.name
        for(const a of step.after??[])requireValue(steps.has(a)&&a!==n,n+' invalid dependency '+a)
        if(step.op==='fill')checkRegion(n,step.target)
        if(step.op==='copy'){
            checkRegion(n,step.source);checkRegion(n,step.target)
            requireValue(step.source.bytes===step.target.bytes,n+' copy size mismatch')
        }
        if(step.op==='visibility'){
            const count=Math.max(1,step.count)
            requireValue(step.planes.bytes%96===0&&step.planes.bytes<=32*96&&
                step.firstVertex+step.vertices<=0xffffffff,n+' invalid views or vertex range')
            const seen:BufferRegion[]=[]
            const check=(r:BufferRegion,scalar:BufferScalar,lanes:number,size:number,kind:BufferKind='structured')=>{
                const b=checkRegion(n,r,true),field=b.fields[0]!
                requireValue(b.fields.length===1&&field.scalar===scalar&&field.lanes===lanes&&
                    b.kind===kind&&r.bytes===size,n+' invalid visibility buffer '+b.name)
                requireValue(seen.every(s=>s.resource!==r.resource||s.offset+s.bytes<=r.offset||
                    r.offset+r.bytes<=s.offset),n+' overlapping visibility storage')
                seen.push(r)
            }
            check(step.spheres,'float',4,count*16)
            check(step.planes,'float',4,step.planes.bytes)
            check(step.masks,'uint',1,count*4)
            check(step.blocks,'uint',4,Math.ceil(count/64)*16)
            check(step.visible,'uint',2,step.visible.bytes)
            check(step.command,'uint',1,16,'draw')
            check(step.status,'uint',1,4)
        }
        if(step.op==='clearImage')checkImage(images,n,step.target,true)
        if(step.op==='transferImage')checkTransfer(images,step)
        if(step.op!=='kernel')return
        identifier(step.entry)
        requireValue(/^[a-f0-9]{64}$/.test(step.module),n+' invalid module digest')
        const g=step.grid,t=step.threads
        requireValue(t.x>0&&t.y>0&&t.z>0,n+' zero workgroup size')
        if(g.mode==='elements')requireValue(t.y===1&&t.z===1,n+' elements require 1D')
        if(g.mode==='indirect'){
            const checked=buffers.get(g.checked)
            requireValue(checkRegion(n,g.args).kind==='dispatch'&&g.args.bytes===12,n+' invalid dispatch arguments')
            requireValue(checked&&checked.kind==='dispatch'&&checked.capacity===4&&checked.name!==g.args.resource&&
                !step.ports.some(p=>p.region?.resource===checked.name),n+' requires a dedicated 16-byte checked buffer')
            requireValue(g.maxGroups.x>0&&g.maxGroups.y>0&&g.maxGroups.z>0,n+' invalid dispatch ceiling')
        }
        unique(step.ports,'port')
        for(const p of step.ports){
            checkSource(n,p)
            if(p.view){
                if(outputs!==undefined){
                    const {pipeline,view}=p.view
                    const producer=outputs?.pipelines.find(t=>t.name===pipeline)
                    requireValue(producer&&producer.views.some(v=>v.name===view),n+' unknown scene view '+pipeline+'.'+view)
                    const schedule=producer.schedule
                    requireValue(!schedule||(schedule.clock==='display'&&schedule.snapshot==='current'),
                        n+' expected a current display view '+pipeline+'.'+view)
                }
                continue
            }
            if(p.image){
                const im=checkImage(images,n,p.image,p.access!=='read')
                requireValue(im.samples===1,n+' invalid texture port '+p.name)
                continue
            }
            if(p.publication)continue
            requireValue(p.region,n+' missing source for '+p.name)
            const b=checkRegion(n,p.region,true)
            if(p.access!=='read'&&g.mode==='elements')requireValue(g.count<=p.region.bytes/b.stride,
                n+' element count exceeds '+b.name)
        }
    })
    validatePalette(plan,buffers)
    unique(plan.draws??[],'draw')
    const checkedArgs=new Set<string>(),drawSources=new Set<string>()
    const layout=layoutOf(surfaceVertex)
    for(const d of plan.draws??[]){
        const b=checkRegion(d.name,d.vertices,true)
        requireValue(b.kind==='vertex'&&b.stride===layout.stride&&b.fields.length===layout.fields.length&&
            b.fields.every((f,i)=>{
                const l=layout.fields[i]!
                return f.name===l.name&&f.offset===l.offset&&f.scalar===l.scalar&&f.lanes===l.lanes
            }),d.name+' incompatible vertex input')
        const capacity=d.vertices.bytes/b.stride
        const index=d.indices&&checkRegion(d.name,d.indices)
        if(index)requireValue(index.kind==='index',d.name+' needs an index buffer')
        if(d.indirect){
            const src=checkRegion(d.name,d.indirect.source),dst=buffers.get(d.indirect.checked)
            const size=index?20:16
            const {maximum=1,stride=size,count}=d.indirect.batch??{}
            requireValue(stride>=size&&stride%4===0&&maximum*24<=0xffffffff&&
                src.kind===(index?'drawIndexed':'draw')&&d.indirect.source.bytes===(maximum-1)*stride+size,
                d.name+' invalid draw command range or stride')
            requireValue(dst&&dst.kind===src.kind&&dst.capacity===6*maximum&&!checkedArgs.has(dst.name),
                d.name+' needs a unique checked draw buffer')
            checkedArgs.add(dst.name)
            drawSources.add(src.name)
            if(count){
                const source=checkRegion(d.name,count.source),safe=buffers.get(count.checked)
                requireValue(source.kind==='count'&&count.source.bytes===4&&safe?.kind==='count'&&
                    safe.capacity===2&&!checkedArgs.has(safe.name),d.name+' invalid draw count buffers')
                drawSources.add(source.name)
                checkedArgs.add(safe.name)
            }
        }else{
            requireValue((d.indices?d.indices.bytes/4:capacity)%3===0,d.name+' needs complete triangles')
            if(index&&d.indices){
                requireValue(index.life==='static'&&seedWords(index)>0,d.name+' direct indices must be immutable')
                const start=d.indices.offset/4,end=start+d.indices.bytes/4
                // File-backed indices are checked against the same range by
                // the offline verifier after loading and by native admission.
                if(index.words)for(let i=start;i<end;++i)
                    requireValue(index.words[i]!<capacity,d.name+' index out of range')
            }
        }
    }
    for(const name of checkedArgs)requireValue(!drawSources.has(name),name+' cannot overwrite a draw source')
    for(const o of plan.readbacks??[]){
        if(o.image)requireValue(!o.source&&checkBox(images,o.name,o.image).im.samples===1,
            o.name+' invalid image readback')
        else{
            requireValue(o.source,o.name+' missing readback source')
            checkRegion(o.name,o.source)
        }
    }
    return plan
}
export function computePlan(spec:{
    buffers?:readonly BufferSpec[]
    images?:readonly TextureSpec[]
    steps:readonly Step[]
    readbacks?:readonly ComputeOutput[]
    draws?:readonly SurfaceDraw[]
    palette?:ComputePlan['palette']
}):ComputePlan {
    const buffers=unique(spec.buffers??[],'buffer'),images=unique(spec.images??[],'image')
    const steps=spec.steps.map(s=>atDeclaration(s,'compute '+s.name,()=>declared(compileStep(s,buffers,images),s)))
    return validateCompute({...computePlanFormat,buffers:[...buffers.values()],steps,
        images:spec.images?[...images.values()]:undefined,palette:spec.palette,
        readbacks:spec.readbacks?[...spec.readbacks]:undefined,draws:spec.draws?[...spec.draws]:undefined})
}
export function compute(plan:ComputePlan):ComputeDocument {
    return validateComputeDocument({...computeDocumentFormat,contract:{...contractVersion},compute:plan})
}
export function validateComputeDocument(value:unknown):ComputeDocument {
    checkRecord(checkComputeDocument,value,'program')
    validateCompute(value.compute,null)
    requireValue(!value.compute.draws?.length,'Surface draws require a scene program')
    requireValue(!value.compute.palette,'Skin palettes require a scene program')
    return value
}
