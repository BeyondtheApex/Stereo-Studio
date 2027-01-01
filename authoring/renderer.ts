/** Independent renderer authoring. Programs are constructed offline and
 * refer only to typed ports, views, immutable shader modules and parameters. */
import {atDeclaration,declared,report} from './locations.js'
import {externalStep,validateExternal,type ExternalPass} from './external.js'
export type {PassPackage,PassBinding,ExternalPass} from './external.js'
import type {RendererIR, RenderResource, RenderSlice, RenderArgument, RenderFormat, RenderStep,
    RenderShader, RenderStage, RenderAccess, RenderBlend, RenderCull, RenderTopology, RenderSemantic,
    RenderLoad, RenderCompare, RenderRect, RenderBuildMode, RenderDepthResolve, RenderSampler, RenderSampling, RenderBuildBudget,
    RenderDepthBias, RenderAttribute, RenderHitGroup, RenderTraceBudget, RenderTextureTable} from './generated/renderer/wire.js'
export type {RendererIR, RenderFormat, RenderSemantic, RenderDepthResolve, RenderSampler, RenderSampling, RenderDepthBias, RenderTextureTable}
/** Independent capture options. Omit them to keep the ordinary recording path. */
export type RenderDiagnostics=Readonly<Partial<NonNullable<RendererIR['diagnostics']>>>

type Kind='image'|'buffer'
export type Description=Readonly<Omit<RenderResource,'initial'>&{initial?:readonly number[]}>
export type View<K extends Kind=Kind>=Readonly<RenderSlice>&{readonly kind:K}
export interface SampledTable {
    readonly kind:'texture-table'
    readonly views:readonly View<'image'>[]
    readonly options:Readonly<RenderTextureTable>
}
export type Acceleration=Readonly<{kind:'acceleration';step:number}>
export type RayTriangles={kind?:'triangles';positions:View<'buffer'>;vertices:number;stride:number;indices?:View<'buffer'>;opaque?:boolean}
export type RayBounds={kind:'aabbs';bounds:View<'buffer'>;count:number;stride:number;opaque?:boolean}
export type RayMesh=RayTriangles|RayBounds
export type RayInstance={id:number;record?:number;mesh?:number;mask?:number;transform?:readonly [
    number,number,number,number,number,number,number,number,number,number,number,number]}
export type RayBuild={mode:RenderBuildMode;instances:readonly RayInstance[];budget?:RenderBuildBudget}
interface Port {
    kind:Kind|'sampler'|'acceleration';binding:number;access:RenderAccess;count?:number
    image?:{scalar:'uint32'|'float32';ms:boolean;array:boolean;dimension?:'3d'|'cube';format?:RenderFormat}
}
interface Constant {offset:number;lanes:number;scalar:'float32'|'int32'|'uint32'}
interface Entry {
    readonly inputs?:readonly number[]
    readonly stage:RenderStage; readonly entry:string; readonly module:string; readonly words:number
    readonly threads?:readonly number[]
    readonly ports:Readonly<Record<string,Port>>
    readonly constants:Readonly<Record<string,Constant>>
}
export type ShaderEntry=Entry
type Values<T extends Entry>={readonly [P in keyof T['ports'] as T['ports'][P]['kind'] extends 'sampler'?never:P]:
    T['ports'][P] extends {kind:'image';count:0}?SampledTable:
    T['ports'][P] extends {kind:'image';count:number}?readonly View<'image'>[]:
    T['ports'][P]['kind'] extends 'acceleration'?Acceleration:T['ports'][P]['kind'] extends 'image'?View<'image'>:View<'buffer'>}&
    {readonly [P in keyof T['ports'] as T['ports'][P]['kind'] extends 'sampler'?P:never]?:RenderSampler|Readonly<RenderSampling>}
type Tuple<N extends number>=N extends 1?number:N extends 2?readonly [number,number]:
    N extends 3?readonly [number,number,number]:readonly [number,number,number,number]
type Parameters<T extends Entry>={readonly [P in keyof T['constants']]:Tuple<T['constants'][P]['lanes']>}
type Program<S extends RenderStage>=RenderShader&{stage:S}
function hitShaders(hit:RenderHitGroup):RenderShader[]{
    return [hit.closest,...(hit.any?[hit.any]:[]),...(hit.intersection?[hit.intersection]:[])]
}
type Attachment={view:View<'image'>;load?:RenderLoad;store?:boolean}
type Color=Attachment&{clear?:Tuple<4>;blend?:RenderBlend;resolve?:View<'image'>}
type Depth=Attachment&{clear?:number;write?:boolean;compare?:RenderCompare;bias?:RenderDepthBias}&(
    {resolve:View<'image'>;resolveMode:RenderDepthResolve}|{resolve?:never;resolveMode?:never})
export type VertexStream={view:View<'buffer'>;stride:number;attributes:readonly RenderAttribute[]}
type Draw={
    name:string;vertex:Program<'vertex'>;fragment:Program<'fragment'>;colors:readonly Color[]
    depth?:Depth;mask?:number;vertices:number;instances?:number
    firstInstance?:number;firstVertex?:number;vertexOffset?:number;viewport?:RenderRect
    stream?:VertexStream;indices?:View<'buffer'>;indirect?:View<'buffer'>;cull?:RenderCull;topology?:RenderTopology
    /** Number of tightly packed indirect commands. Every command passes the GPU bounds checks. */
    drawCount?:number
}
export type MeshDraw=Omit<Draw,'vertex'|'vertices'|'instances'|'stream'|'indices'|'firstVertex'|'firstInstance'|'vertexOffset'|'drawCount'>&{
    mesh:Program<'mesh'>;task?:Program<'task'>;groups:Tuple<3>
}
type ImageOptions={
    width:number;height:number;format:Exclude<RenderFormat,'buffer'>;semantic:RenderSemantic
    depth?:number;cube?:boolean;layers?:number;mips?:number;samples?:1|2|4|8;initial?:readonly number[]|Uint8Array
}
function check(ok:unknown,message:string):asserts ok {if(!ok)throw Error(message)}
export function samplerKey(value:RenderSampling|RenderSampler='nearest-clamp'){
    if(value==='trilinear-repeat')return value // device-dependent anisotropy
    const s:RenderSampling=typeof value!=='string'?value:value==='nearest-clamp'?{maxLod:0}:
        {min:'linear',mag:'linear',mip:'linear',maxLod:0,compare:value==='linear-less-equal'?'less-equal':undefined}
    checkSampling(s,'Sampler')
    return JSON.stringify([s.min??'nearest',s.mag??'nearest',s.mip??'nearest',
        s.u??'clamp',s.v??'clamp',s.w??'clamp',s.minLod??0,s.maxLod??1000,s.bias??0,s.compare,s.anisotropy??1])
}
function checkSampling(s:RenderSampling,label:string){
    check([s.min,s.mag,s.mip].every(f=>f===undefined||f==='linear'||f==='nearest')&&
          [s.u,s.v,s.w].every(m=>m===undefined||['clamp','repeat','mirror','border'].includes(m))&&
          (s.compare===undefined||['less','less-equal','equal','greater','greater-equal','always'].includes(s.compare))&&
          [s.minLod,s.maxLod,s.bias,s.anisotropy].every(x=>x===undefined||typeof x==='number'&&Number.isFinite(Math.fround(x)))&&
          (s.minLod??0)>=0&&(s.maxLod??1000)>=(s.minLod??0)&&(s.anisotropy??1)>=1,label+' invalid sampler range')
}
function checkTable(t:Readonly<RenderTextureTable>,n:number,label:string){
    const size=t.variable??t.capacity
    check(Number.isInteger(t.capacity)&&t.capacity>0&&t.capacity<=4096&&Number.isInteger(size)&&
        size<=t.capacity&&n>0&&n<=size&&(n===size||t.partial===true)&&
        [t.partial,t.updateAfterBind].every(v=>v===undefined||typeof v==='boolean'),label+' invalid runtime table')
}
function tableKey(t:RenderTextureTable|undefined){
    return t&&JSON.stringify([t.capacity,t.variable,!!t.partial,!!t.updateAfterBind])
}
function compressed(format:RenderFormat){return format.startsWith('bc')}
/** Exact packed byte length for one level. Compressed edges occupy a full block. */
export function imageBytes(format:Exclude<RenderFormat,'buffer'>,width:number,height:number,layers=1,depth=1){
    check((depth===1||layers===1)&&[width,height,layers,depth].every(x=>Number.isSafeInteger(x)&&x>0&&x<=65536),'Invalid packed image shape')
    if(compressed(format))return Math.ceil(width/4)*Math.ceil(height/4)*layers*depth*16
    const stride=format==='r8-unorm'?1:format==='rg8-unorm'||format==='r16-float'?2:
        format==='rgba16-float'?8:format==='rgba32-float'?16:4
    return width*height*layers*depth*stride
}
function words(initial:Uint8Array,size:number){
    check(initial.length===size,'Expected tightly packed initial image bytes')
    const packed=new Uint32Array(Math.ceil(size/4))
    for(let i=0;i<size;i++)packed[i>>>2]=packed[i>>>2]!|initial[i]!<<(8*(i%4))
    return [...packed]
}
function pack(layout:Constant,value:unknown,dest:Uint32Array,label:string){
    const data=Array.isArray(value)?value:[value]
    check(data.length===layout.lanes&&layout.offset+data.length<=dest.length,'Bad constant width '+label)
    for(const [i,x] of data.entries()){
        const at=layout.offset+i
        if(layout.scalar==='float32'){
            check(typeof x==='number'&&Number.isFinite(Math.fround(x)),'Invalid float '+label)
            new Float32Array(dest.buffer)[at]=x
        }else{
            check(Number.isInteger(x)&&(layout.scalar==='int32'?x===(x|0):x===(x>>>0)),'Invalid integer '+label)
            dest[at]=x
        }
    }
}

export class Renderer {
    private readonly resources:RenderResource[]=[]
    private readonly steps:RenderStep[]=[]
    private readonly views=new WeakSet<object>()
    private readonly descriptions=new WeakMap<RenderResource,Description>()
    private readonly hierarchies=new WeakSet<object>()
    private readonly entries=new WeakMap<object,Entry>()
    private enqueue(step:RenderStep){this.steps.push(declared(step))}
    private add<K extends Kind>(kind:K,r:RenderResource):View<K>{
        const index=this.resources.push(declared(r))-1
        return this.make({index,kind,mip:0,first:0,count:kind==='buffer'?r.width:r.layers})
    }
    private make<K extends Kind>(v:View<K>):View<K>{this.views.add(v);return Object.freeze(v)}
    private ref(v:View):RenderSlice{
        check(this.views.has(v),'Foreign renderer view')
        const {index,mip,first,count,levels}=v
        return levels===undefined?{index,mip,first,count}:{index,mip,first,count,levels}
    }
    // Logical resource declaration. A slice still reports the underlying
    // allocation; its own mip and range remain on the caller's View.
    describe(v:View):Description{
        const resource=this.resources[this.ref(v).index]!
        let result=this.descriptions.get(resource)
        if(!result){
            const {initial,...fields}=resource
            result=Object.freeze(initial?{...fields,initial:Object.freeze([...initial])}:fields)
            this.descriptions.set(resource,result)
        }
        return result
    }
    image(name:string,options:ImageOptions){
        const {width,height,format,semantic,depth,cube,layers=cube?6:1,mips=1,samples=1,initial}=options
        return this.add('image',{name,width,height,format,semantic,layers,mips,samples,depth,cube,
            external:false,initial:initial instanceof Uint8Array?words(initial,imageBytes(format,width,height,layers,depth)):
                initial&&[...initial]})
    }
    buffer(name:string,bytes:number,initial?:readonly number[]){
        return this.add('buffer',{name,width:bytes,height:1,layers:1,mips:1,samples:1,format:'buffer',
            semantic:'data',initial:initial&&[...initial],external:false})
    }
    // A borrowed texture defaults to the complete published mip chain.
    // Selected subviews remain owned by the same producer lease.
    externalImage(name:string,options:Omit<ImageOptions,'initial'>&{streamMips?:boolean}){
        const view=this.image(name,options)
        const r=this.resources[view.index]!
        r.external=true
        if(options.streamMips!==undefined)r.streamMips=options.streamMips
        return view
    }
    externalBuffer(name:string,bytes:number){
        const view=this.buffer(name,bytes)
        this.resources[view.index]!.external=true
        return view
    }
    // Buffers use byte ranges. Images use whole layers of one mip.
    slice<K extends Kind>(root:View<K>,first:number,count:number,mip=root.mip):View<K>{
        this.ref(root)
        check(first>=0&&count>0&&first+count<=root.count,'Out of range slice')
        check(root.levels===undefined||mip===root.mip,'Select a subrange with levels()')
        return this.make({...root,first:root.first+first,count,mip})
    }
    // Sample a contiguous mip range. The base level is relative to the
    // supplied view; level zero in the shader maps to the new base.
    levels(root:View<'image'>,base:number,count:number):View<'image'>{
        const r=this.describe(root)
        check(Number.isInteger(base)&&base>=0&&Number.isInteger(count)&&count>0&&
            base+count<=(root.levels??r.mips-root.mip),'Invalid sampled mip range')
        return this.make({...root,mip:root.mip+base,levels:count})
    }
    /** A dense initialized prefix. Only the optional unused tail may be unbound. */
    table(views:readonly View<'image'>[],options:Readonly<RenderTextureTable>):SampledTable{
        checkTable(options,views.length,'Renderer')
        for(const v of views)check(v.kind==='image'&&this.views.has(v),'Foreign table view')
        return Object.freeze({kind:'texture-table',views:Object.freeze([...views]),options:Object.freeze({...options})})
    }
    bind<const T extends Entry>(s:T,values:NoInfer<Values<T>>,params:NoInfer<Parameters<T>>):Program<T['stage']>{
        const args:RenderArgument[]=[],constants=new Uint32Array(s.words)
        const supplied=values as Record<string,View|Acceleration|SampledTable|View<'image'>[]>
        for(const [name,p] of Object.entries(s.ports)){
            const {binding,access}=p
            if(p.kind==='sampler'){
                const value=(values as Record<string,RenderSampler|RenderSampling>)[name]
                if(typeof value==='object'){
                    checkSampling(value,s.entry+'.'+name)
                    args.push({name,binding,access,sampling:{...value}})
                }else args.push({name,binding,access,sampler:value})
                continue
            }
            const v=supplied[name]
            const imageView=(view:View)=>{
                const slice=this.ref(view),r=this.resources[slice.index]!,type=p.image
                if(type){
                    const port=s.entry+'.'+name
                    check((type.scalar==='uint32')===(r.format==='r32-uint'),port+' texel type')
                    check(type.ms===(r.samples>1)&&(type.dimension==='3d'?r.depth!==undefined&&slice.count===1:
                        type.dimension==='cube'?r.cube&&slice.first%6===0&&(type.array?slice.count%6===0:slice.count===6):
                        r.depth===undefined&&(type.array||slice.count===1)),port+' image view mismatch')
                    check(!type.format||type.format===r.format,port+' storage image format')
                }
                return slice
            }
            if(p.count===0){
                const label=s.entry+'.'+name
                check(p.kind==='image'&&access==='sample'&&v&&!Array.isArray(v)&&v.kind==='texture-table',
                    'Expected runtime table at '+label)
                checkTable(v.options,v.views.length,label)
                args.push({name,binding,access,table:{...v.options},views:Array.from(v.views,image=>{
                    check(image?.kind==='image','Expected sampled image at '+label)
                    return imageView(image)
                })})
                continue
            }
            if(p.count!==undefined){
                check(p.kind==='image'&&access==='sample'&&Array.isArray(v)&&v.length===p.count,
                    'Expected '+p.count+' images at '+s.entry+'.'+name)
                const views=Array.from(v,image=>{
                    check(image?.kind==='image','Expected sampled image at '+s.entry+'.'+name)
                    return imageView(image)
                })
                args.push({name,binding,access,views})
                continue
            }
            check(v&&!Array.isArray(v)&&v.kind!=='texture-table'&&v.kind===p.kind,'Missing or incompatible port '+s.entry+'.'+name)
            if(v.kind==='acceleration'){
                check(this.hierarchies.has(v),'Foreign acceleration structure')
                args.push({name,binding,access,acceleration:v.step})
            }else args.push({name,binding,access,view:v.kind==='image'?imageView(v):this.ref(v)})
        }
        check(Object.keys(values).every(name=>Object.hasOwn(s.ports,name)),'Unexpected port at '+s.entry)
        for(const [name,p] of Object.entries(s.constants))
            pack(p,(params as Record<string,unknown>)[name],constants,s.entry+'.'+name)
        check(Object.keys(params).length===Object.keys(s.constants).length,'Unexpected constant at '+s.entry)
        const result={entry:s.entry,module:s.module,stage:s.stage as T['stage'],args,constants:[...constants]}
        this.entries.set(result,s)
        return result
    }
    private hierarchy():Acceleration{
        const handle=Object.freeze({kind:'acceleration',step:this.steps.length} as const)
        this.hierarchies.add(handle)
        return handle
    }
    externalAcceleration(name:string):Acceleration{
        const handle=this.hierarchy()
        this.enqueue({op:'acquire',name})
        return handle
    }
    acceleration(name:string,geometry:readonly RayMesh[],{mode,instances:placements,budget}:RayBuild):Acceleration{
        const meshes=geometry.map(m=>m.kind==='aabbs'?{
            kind:m.kind,stream:this.ref(m.bounds),count:m.count,stride:m.stride,opaque:m.opaque??true
        }:{
            kind:'triangles' as const,stream:this.ref(m.positions),count:m.vertices,stride:m.stride,
            opaque:m.opaque??true,...(m.indices&&{indices:this.ref(m.indices)})
        })
        const identity=[1,0,0,0,0,1,0,0,0,0,1,0]
        const instances=placements.map(v=>({id:v.id,mesh:v.mesh??0,record:v.record??0,mask:v.mask??255,transform:[...(v.transform??identity)]}))
        const handle=this.hierarchy()
        this.enqueue({op:'build',name,meshes,mode,instances,...(budget&&{budget:{...budget}})})
        return handle
    }
    trace(name:string,program:{
        generation:Program<'raygeneration'>;misses:readonly Program<'miss'>[]
        hits:readonly {closest:Program<'closesthit'>;any?:Program<'anyhit'>;intersection?:Program<'intersection'>}[]
        callables?:readonly Program<'callable'>[];recursion?:number;budget?:RenderTraceBudget
    },size:Tuple<3>|{indirect:View<'buffer'>;limit:Tuple<3>}){
        const {generation,misses,hits,callables=[],recursion=1,budget}=program
        check([generation,...misses,...hits.flatMap(hitShaders),...callables].every(stage=>this.entries.has(stage)),'Foreign program '+name)
        this.enqueue({op:'trace',name,generation,misses:[...misses],hits:hits.map(h=>({...h})),callables:[...callables],
            recursion,...(budget&&{budget:{...budget}}),
            ...('indirect' in size?{indirect:this.ref(size.indirect),extent:[...size.limit]}:{extent:[...size]})})
    }
    draw(d:Draw){
        check(!('mesh' in d||'task' in d||'groups' in d),'Unexpected mesh state '+d.name)
        this.raster(d)
    }
    /** A direct group grid, or its inclusive ceiling when a GPU command is provided. */
    drawMesh(d:MeshDraw){
        check(!['vertex','stream','indices','vertices','instances','firstInstance','firstVertex','vertexOffset','drawCount']
            .some(field=>field in d),'Unexpected vertex state '+d.name)
        this.raster(d)
    }
    private raster(d:Draw|MeshDraw){
        const entry='mesh' in d?d.mesh:d.vertex
        check(this.entries.has(entry)&&this.entries.has(d.fragment)&&
            (!('task' in d)||!d.task||this.entries.has(d.task)),'Foreign program '+d.name)
        this.enqueue({op:'graphics',name:d.name,...('mesh' in d?
            {mesh:{shader:d.mesh,task:d.task,groups:[...d.groups] as [number,number,number]}}:{vertex:d.vertex}),fragment:d.fragment,
            cull:d.cull??'none',topology:d.topology??'triangles',mask:d.mask??0,
            ...('mesh' in d?{vertices:0,instances:0,firstVertex:0,firstInstance:0,vertexOffset:0}:{
                vertices:d.vertices,instances:d.instances??1,indices:d.indices&&this.ref(d.indices),drawCount:d.drawCount,
                stream:d.stream&&{view:this.ref(d.stream.view),stride:d.stream.stride,attributes:[...d.stream.attributes]},
                firstVertex:d.firstVertex??0,firstInstance:d.firstInstance??0,vertexOffset:d.vertexOffset??0}),viewport:d.viewport,
            indirect:d.indirect&&this.ref(d.indirect),
            colors:d.colors.map(c=>({view:this.ref(c.view),clear:[...(c.clear??[0,0,0,1])],blend:c.blend??'opaque',
                load:c.load??'clear',store:c.store??true,resolve:c.resolve&&this.ref(c.resolve)})),
            depth:d.depth&&{view:this.ref(d.depth.view),clear:d.depth.clear??1,write:d.depth.write??true,
                resolve:d.depth.resolve&&this.ref(d.depth.resolve),resolveMode:d.depth.resolveMode,
                bias:d.depth.bias,
                load:d.depth.load??'clear',store:d.depth.store??true,compare:d.depth.compare??'less'}})
    }
    dispatch(name:string,kernel:Program<'compute'>,grid:Tuple<3>|{indirect:View<'buffer'>;limit:Tuple<3>}){
        check(this.entries.has(kernel),'Foreign program '+name)
        this.enqueue({op:'compute',name,kernel,...('indirect' in grid?
            {indirect:this.ref(grid.indirect),groups:[...grid.limit]}:{groups:[...grid]})})
    }
    /** Width reflected from an actual bound entry for one-dimensional workloads. */
    groupWidth(kernel:Program<'compute'>){
        const t=this.entries.get(kernel)?.threads
        check(t&&t.length===3&&t[0]&&t[1]===1&&t[2]===1,kernel.entry+' needs a local one-dimensional compute entry')
        return t[0]
    }
    elements(name:string,kernel:Program<'compute'>,count:number){
        const width=this.groupWidth(kernel)
        check(Number.isSafeInteger(count)&&count>=0,name+' invalid element count')
        this.dispatch(name,kernel,[Math.ceil(count/width),1,1])
    }
    /** Describe a native recording step. The builder reads the selected
     * manifest; loading and instance creation belong to the host. */
    external(spec:ExternalPass){this.enqueue(externalStep(spec,v=>this.ref(v)))}
    copy<K extends Kind>(name:string,source:View<K>,target:View<NoInfer<K>>){
        this.enqueue({op:'copy',name,source:this.ref(source),target:this.ref(target)})
    }
    plan(outputs:Readonly<Record<string,{view:View;readback?:boolean}>>,diagnostics?:RenderDiagnostics):RendererIR {
        const ir:RendererIR={format:'studio-renderer',version:2,resources:[...this.resources],steps:[...this.steps],
            outputs:Object.entries(outputs).map(([name,{view,readback=false}])=>({name,view:this.ref(view),readback}))}
        if(diagnostics){
            const {labels=false,graph=false,timing=false,resources=false}=diagnostics
            if(labels||graph||timing||resources)ir.diagnostics={labels,graph,timing,resources}
        }
        // Drop absent optionals before the independent schema checker.
        const snapshot:RendererIR=JSON.parse(JSON.stringify(ir))
        for(const [i,item] of snapshot.steps.entries())declared(item,ir.steps[i])
        for(const [i,item] of snapshot.resources.entries())declared(item,ir.resources[i])
        for(const item of snapshot.outputs)declared(item)
        validateRenderer(snapshot)
        return snapshot
    }
}

export function validateRenderer(ir:RendererIR){
    const unique=(rows:readonly {name:string}[],where:string)=>{
        const used=new Set<string>()
        for(const row of rows){
            const {name}=row
            if(!/^[A-Za-z_][A-Za-z_0-9.-]{0,95}$/.test(name)||used.has(name))
                report(Error(where+' name '+name),row,where)
            used.add(name)
        }
    }
    unique(ir.resources,'resource');unique(ir.steps,'step');unique(ir.outputs,'output')
    const ready=ir.resources.map(r=>atDeclaration(r,'resource '+r.name,()=>{
        const buffer=r.format==='buffer'
        check(!buffer||r.depth===undefined&&r.cube===undefined&&r.width%4===0&&r.height===1&&r.layers===1&&r.mips===1&&r.samples===1&&r.semantic==='data',r.name+' buffer layout')
        check((r.format==='depth32-float')===(r.semantic==='depth')&&
            (r.format!=='r32-uint'||r.semantic==='data'),r.name+' incompatible semantic')
        check(!r.format.endsWith('-srgb')||r.semantic==='linear',r.name+' sRGB requires linear sampling')
        check(!compressed(r.format)||r.samples===1,r.name+' compressed images cannot be multisampled')
        check(buffer||r.width<=65536&&r.height<=65536&&r.layers<=65536&&
            (r.depth===undefined||Number.isInteger(r.depth)&&r.depth>0&&r.depth<=65536&&r.layers===1&&!r.cube&&r.samples===1)&&
            (!r.cube||r.layers%6===0&&r.width===r.height&&r.samples===1)&&
            r.mips<=32-Math.clz32(Math.max(r.width,r.height,r.depth??1))&&[1,2,4,8,16,32,64].includes(r.samples)&&
            (r.samples===1||r.mips===1),r.name+' invalid image dimensions')
        check(!r.external||!r.initial,r.name+' external layout')
        check(r.streamMips===undefined||!buffer&&r.external&&r.samples===1&&r.mips>1,
            r.name+' mip streaming needs a single-sampled external mip chain')
        if(r.initial){
            const bytes=r.format==='buffer'?r.width:imageBytes(r.format,r.width,r.height,r.layers,r.depth)
            check(r.samples===1&&r.initial.length===Math.ceil(bytes/4),r.name+' initial length')
            check(bytes%4===0||r.initial.at(-1)!>>>(8*(bytes%4))===0,r.name+' nonzero image padding')
        }
        return r.initial||r.external?Array.from({length:r.external?r.mips:1},(_,mip)=>
            ({mip,first:0,count:buffer?r.width:r.layers})):[]
    }))
    const mutable=new Set<number>(),fixed=new Set<number>()
    function access(s:RenderSlice,site:string,write=false,store=true){
        const r=ir.resources[s.index]
        check(r&&s.levels===undefined&&s.mip<r.mips&&s.count>0&&s.first+s.count<=(r.format==='buffer'?r.width:r.layers),site+' out of range')
        check(r.format!=='buffer'||s.first%4===0&&s.count%4===0,site+' buffer alignment')
        const known=ready[s.index]!
        let lo=s.first,hi=lo+s.count
        if(write){
            check(!r.external,site+' cannot overwrite external '+r.name)
            check(!fixed.has(s.index),site+' cannot overwrite fixed geometry '+r.name)
            mutable.add(s.index)
            const next=[]
            for(const v of known){
                const end=v.first+v.count
                if(v.mip!==s.mip||v.first>hi||end<lo)next.push(v)
                else if(store){lo=Math.min(lo,v.first);hi=Math.max(hi,end)}
                else{
                    if(v.first<lo)next.push({...v,count:lo-v.first})
                    if(end>hi)next.push({...v,first:hi,count:end-hi})
                }
            }
            if(store)next.push({mip:s.mip,first:lo,count:hi-lo})
            ready[s.index]=next
        }else check(known.some(v=>v.mip===s.mip&&v.first<=s.first&&v.first+v.count>=s.first+s.count),
            site+' uninitialized read of '+r.name)
        return r
    }
    const instances=new Set<string>(),queueOwners=new Set<number>()
    for(const [index,step] of ir.steps.entries())atDeclaration(step,'step '+index+' '+step.name,()=>{
        const {name}=step
        if(step.op==='external')return validateExternal(step,ir.resources,access,instances,queueOwners)
        if(step.op==='acquire')return
        if(step.op==='copy'){
            const a=access(step.source,name),b=access(step.target,name,true)
            const extent=(size:number,mip:number)=>Math.max(1,Math.floor(size/2**mip))
            check((!a.external||a.format==='buffer')&&a!==b&&a.format===b.format&&a.semantic===b.semantic&&
                step.source.count===step.target.count&&(a.format==='buffer'||
                extent(a.width,step.source.mip)===extent(b.width,step.target.mip)&&
                extent(a.height,step.source.mip)===extent(b.height,step.target.mip)&&
                (a.depth===undefined?b.depth===undefined:b.depth!==undefined&&
                    extent(a.depth,step.source.mip)===extent(b.depth,step.target.mip))&&
                (a.samples===b.samples||b.samples===1&&a.semantic!=='depth')),name+' incompatible copy')
            return
        }
        if(step.op==='build'){
            const {meshes,instances,budget}=step
            let primitives=0
            for(const {stream:positions,count:vertices,kind,stride,indices} of meshes){
                const stream=access(positions,name)
                const elements=indices?indices.count/4:vertices
                const boxes=kind==='aabbs'
                check(stream.format==='buffer'&&(boxes?
                    !indices&&stride>=24&&stride%8===0&&positions.first%8===0:
                    vertices>=3&&elements%3===0&&stride>=12&&stride%4===0)&&
                    (vertices-1)*stride+(boxes?24:12)<=positions.count,name+' invalid geometry stream')
                if(boxes&&stream.initial){
                    const bits=new DataView(new ArrayBuffer(4))
                    const read=(i:number)=>{bits.setUint32(0,stream.initial![i]!);return bits.getFloat32(0)}
                    for(let n=0;n<vertices;++n)for(let k=0;k<3;++k){
                        const i=(positions.first+n*stride)/4+k,lo=read(i),hi=read(i+3)
                        check(Number.isFinite(lo)&&Number.isFinite(hi)&&lo<=hi,name+' invalid AABB')
                    }
                }
                if(step.mode==='fixed'){
                    check(stream.initial&&!mutable.has(positions.index),name+' fixed geometry requires immutable vertices')
                    fixed.add(positions.index)
                }
                if(indices){
                    const table=access(indices,name)
                    check(table.format==='buffer'&&table.initial&&!mutable.has(indices.index),name+' require immutable indices')
                    fixed.add(indices.index)
                    for(let i=indices.first/4;i<(indices.first+indices.count)/4;++i)
                        check(table.initial[i]!<vertices,name+' index outside vertex range')
                }
                primitives+=boxes?vertices:elements/3
            }
            check(!budget?.primitives||primitives<=budget.primitives,name+' primitive budget')
            check(!budget?.updates||step.mode==='update',name+' update budget requires update mode')
            const used=new Set<number>()
            for(const item of instances){
                check(item.mesh<meshes.length,name+' invalid instance mesh')
                used.add(item.mesh)
                const m=item.transform.map(Math.fround)
                const det=m[0]!*(m[5]!*m[10]!-m[6]!*m[9]!)-m[1]!*(m[4]!*m[10]!-m[6]!*m[8]!)+
                    m[2]!*(m[4]!*m[9]!-m[5]!*m[8]!)
                check(m.every(Number.isFinite)&&Number.isFinite(det)&&det!==0,name+' invalid instance transform')
            }
            check(used.size===meshes.length,name+' unused BLAS')
            return
        }
        if(step.op==='graphics'){
            const m=step.mesh
            check(Boolean(step.vertex)!==Boolean(m),name+' expected one geometry stage')
            if(m){
                check(!step.vertices&&!step.instances&&!step.indices&&!step.stream&&
                    !step.firstInstance&&!step.firstVertex&&!step.vertexOffset,name+' mesh draw has vertex state')
                check(m.groups.every(n=>n>0)&&m.groups.reduce((a,b)=>a*b,1)<=0xffffffff,name+' mesh group ceiling')
                check(m.shader.stage==='mesh'&&(!m.task||m.task.stage==='task'),name+' mesh shader stage')
            }else check(step.vertices>0&&step.instances>0&&step.vertex?.stage==='vertex',name+' vertex draw')
        }
        const programs=step.op==='graphics'?(step.mesh?
            [...(step.mesh.task?[step.mesh.task]:[]),step.mesh.shader,step.fragment]:[step.vertex!,step.fragment]):step.op==='trace'?
            [step.generation,...step.misses,...step.hits.flatMap(hitShaders),...step.callables]:[step.kernel]
        check(step.op==='graphics'?step.fragment.stage==='fragment':
            step.op==='compute'?step.kernel.stage==='compute':step.generation.stage==='raygeneration'&&
            step.misses.every(s=>s.stage==='miss')&&step.hits.every(h=>
                h.closest.stage==='closesthit'&&(!h.any||h.any.stage==='anyhit')&&
                (!h.intersection||h.intersection.stage==='intersection'))&&step.callables.every(s=>s.stage==='callable'),
            name+' shader stage')
        if(step.op==='trace')check(step.extent.every(n=>n>0)&&
            step.extent.reduce((product,n)=>product*n,1)<=0xffffffff,name+' invalid trace extent')
        const writes:RenderSlice[]=[],reads:RenderSlice[]=[]
        const sample=(s:RenderSlice)=>{
            const r=ir.resources[s.index]
            check(r&&r.format!=='buffer'&&s.mip<r.mips,name+' invalid sample view')
            check(!r.streamMips||s.mip===0&&s.levels===undefined,name+' streaming requires the resident chain')
            const count=s.levels??(r.external?r.mips-s.mip:1)
            check(Number.isInteger(count)&&count>0&&count<=r.mips-s.mip,name+' invalid mip count')
            for(let i=0;i<count;++i)reads.push({index:s.index,first:s.first,count:s.count,mip:s.mip+i})
        }
        const discard=new Set<RenderSlice>()
        const shared=new Map<number,RenderArgument>()
        let constants:number[]|undefined
        for(const shader of programs){
            unique(shader.args,shader.entry)
            if(shader.constants.length){
                check(!constants||constants.length===shader.constants.length&&
                    constants.every((v,i)=>v===shader.constants[i]),name+' incompatible stage constants')
                constants=shader.constants
            }
            const bindings=new Set<number>()
            for(const arg of shader.args){
                if(step.op==='graphics'&&step.mesh)
                    check(arg.access!=='write'&&arg.access!=='update',name+' mesh resources are read-only')
                check(!bindings.has(arg.binding),name+' duplicate binding')
                bindings.add(arg.binding)
                if(arg.sampling!==undefined){
                    check(arg.sampler===undefined&&arg.access==='sampler',name+' invalid sampler descriptor')
                    checkSampling(arg.sampling,name+'.'+arg.name)
                }
                check(arg.sampler===undefined||arg.access==='sampler'&&
                    ['nearest-clamp','linear-clamp','trilinear-repeat','linear-less-equal'].includes(arg.sampler),
                    name+' invalid sampler '+arg.name)
                const table=arg.views
                if(arg.table!==undefined){
                    check(table,name+' missing runtime table views')
                    checkTable(arg.table,table.length,name+'.'+arg.name)
                }
                if(table){
                    check(arg.access==='sample'&&!arg.view&&arg.acceleration===undefined&&
                        table.length>0&&table.length<=4096&&table.every(v=>ir.resources[v.index]?.format!=='buffer'),
                        name+' invalid sampled image table '+arg.name)
                }
                const old=shared.get(arg.binding)
                if(old){
                    const a=old.view,b=arg.view
                    const sameTable=tableKey(old.table)===tableKey(arg.table)&&old.views?.length===table?.length&&(!table||table.every((view,i)=>{
                        const before=old.views?.[i]
                        return before?.index===view.index&&before.first===view.first&&before.count===view.count&&before.mip===view.mip&&before.levels===view.levels
                    }))
                    check(old.access===arg.access&&old.acceleration===arg.acceleration&&
                        samplerKey(old.sampling??old.sampler)===samplerKey(arg.sampling??arg.sampler)&&
                        a?.index===b?.index&&a?.first===b?.first&&a?.count===b?.count&&a?.mip===b?.mip&&a?.levels===b?.levels&&sameTable,
                        name+' incompatible shared binding')
                    continue
                }
                check(shared.size<128,name+' too many descriptors')
                shared.set(arg.binding,arg)
                if(table){table.forEach(sample);continue}
                if(arg.access==='query'){
                    const source=arg.acceleration
                    check(!arg.view&&source!==undefined&&source<index&&
                        (ir.steps[source]?.op==='build'||ir.steps[source]?.op==='acquire'),
                        name+' invalid acceleration reference')
                    continue
                }
                check(arg.acceleration===undefined,name+' unexpected acceleration reference')
                if(arg.access==='sampler'){check(!arg.view,name+' unexpected sampler resource');continue}
                check(arg.view,name+' missing port '+arg.name)
                const format=ir.resources[arg.view.index]?.format
                if(format&&format!=='buffer'&&arg.access!=='sample')
                    check(!compressed(format)&&format!=='depth32-float'&&!format.endsWith('-srgb'),
                        name+' unsupported storage image format')
                const partial=(step.op==='compute'&&(step.indirect||step.groups.includes(0)))||
                    (step.op==='trace'&&step.indirect)
                if(arg.access==='update'||(partial&&arg.access==='write')){access(arg.view,name);writes.push(arg.view)}
                else if(arg.access==='write')writes.push(arg.view)
                else if(arg.access==='sample')sample(arg.view)
                else reads.push(arg.view)
            }
        }
        for(const arg of shared.values())if(arg.table?.variable!==undefined)
            check(arg.binding===Math.max(...shared.keys()),name+' variable table must have the highest binding')
        if(step.op==='graphics'&&step.drawCount!==undefined)
            check(!step.mesh&&step.indirect&&Number.isSafeInteger(step.drawCount)&&step.drawCount>0,name+' invalid draw count')
        if(step.indirect){
            check(step.indirect.count===(step.op==='graphics'&&!step.mesh?(step.indices?20:16)*(step.drawCount??1):12)&&
                ir.resources[step.indirect.index]?.format==='buffer',name+' indirect command size')
            if(step.op==='compute')check(step.groups.every(n=>n>0),name+' invalid indirect ceiling')
            reads.push(step.indirect)
        }
        if(step.op==='graphics'){
            check(step.colors.length||step.depth,name+' needs an attachment')
            const bias=step.depth?.bias
            if(bias)check([bias.constant,bias.slope].every(v=>Number.isFinite(Math.fround(v))),name+' invalid depth bias')
            check(!!step.indices||!step.vertexOffset,name+' vertex offset without indices')
            if(step.stream){
                const {view,stride,attributes}=step.stream
                const r=ir.resources[view.index]
                check(r?.format==='buffer'&&stride>=4&&stride%4===0&&view.first%4===0&&view.count%stride===0,
                    name+' invalid vertex stream')
                const rows=view.count/stride
                check(attributes.length>0&&new Set(attributes.map(a=>a.location)).size===attributes.length&&
                    attributes.every(a=>a.offset%4===0&&a.offset+a.lanes*4<=stride),name+' invalid vertex attributes')
                if(step.indirect||!step.indices)check(step.firstVertex+step.vertices<=rows,name+' vertex range')
                else if(ir.resources[step.indices.index]?.initial){
                    const data=ir.resources[step.indices.index]!.initial!
                    const first=step.indices.first/4+step.firstVertex
                    check(step.firstVertex+step.vertices<=step.indices.count/4,name+' index overflow')
                    for(let i=first;i<first+step.vertices;i++){
                        const id=data[i]!+step.vertexOffset
                        check(id>=0&&id<rows,name+' index outside vertex stream')
                    }
                }
                reads.push(view)
            }
            check(!step.indirect||!(step.firstVertex||step.vertexOffset||step.firstInstance),name+' indirect offsets')
            check(step.firstInstance+step.instances<=2**32&&step.firstVertex+step.vertices<=2**32,name+' draw overflow')
            if(step.indices&&!step.indirect)check(step.firstVertex+step.vertices<=step.indices.count/4,name+' index overflow')
            let signature:string|undefined
            for(const c of [...step.colors,...(step.depth?[step.depth]:[])]){
                const r=ir.resources[c.view.index]
                const width=r&&Math.max(1,Math.floor(r.width/2**c.view.mip))
                const height=r&&Math.max(1,Math.floor(r.height/2**c.view.mip))
                const v=step.viewport
                check(r&&!r.depth&&r.format!=='buffer'&&!compressed(r.format)&&(r.semantic==='depth')===('compare' in c)&&
                    (step.mask?32-Math.clz32(step.mask)<=c.view.count:c.view.count===1)&&
                    c.view.first+c.view.count<=r.layers,name+' incompatible attachment')
                const shape=width+'x'+height+'x'+r.samples
                check(!signature||signature===shape,name+' mismatched attachment dimensions')
                signature=shape
                if('compare' in c)check(Boolean(c.resolve)===Boolean(c.resolveMode),name+' depth resolve mode')
                if(c.resolve){
                    const dst=ir.resources[c.resolve.index]
                    check(dst&&!dst.depth&&r.samples>1&&dst.samples===1&&r.format===dst.format&&r.semantic===dst.semantic&&
                        c.resolve.count===c.view.count&&c.resolve.first+c.resolve.count<=dst.layers&&
                        Math.max(1,Math.floor(dst.width/2**c.resolve.mip))===width&&
                        Math.max(1,Math.floor(dst.height/2**c.resolve.mip))===height,name+' incompatible resolve')
                }
                check(!v||width&&height&&v.x+v.width<=width&&v.y+v.height<=height,name+' invalid viewport')
                if(c.load==='discard')check(('blend' in c?c.blend==='opaque':c.compare==='always'&&(c.write||!(c.store||c.resolve)))&&
                    (!(c.store||c.resolve)||!step.viewport),name+' discard requires full replacement')
                for(let bits=step.mask||1;bits;bits&=bits-1){
                    const layer=31-Math.clz32(bits&-bits)
                    const s={...c.view,first:c.view.first+layer,count:1}
                    if(c.resolve)writes.push({...c.resolve,first:c.resolve.first+layer,count:1})
                    if(c.load==='load')access(s,name)
                    if(!c.store)discard.add(s)
                    writes.push(s)
                }
            }
            if(step.indices)reads.push(step.indices)
        }
        for(const s of reads)access(s,name)
        const overlap=(a:RenderSlice,b:RenderSlice)=>a.index===b.index&&a.mip===b.mip&&a.first<b.first+b.count&&b.first<a.first+a.count
        for(const [i,s] of writes.entries()){
            check(!reads.some(v=>overlap(v,s))&&!writes.slice(0,i).some(v=>overlap(v,s)),name+' conflicting write')
            access(s,name,true,!discard.has(s))
        }
    })
    for(const o of ir.outputs)atDeclaration(o,'output '+o.name,()=>{
        const r=access(o.view,o.name)
        check(!r.external&&(!o.readback||r.samples===1),o.name+' invalid output')
    })
}
