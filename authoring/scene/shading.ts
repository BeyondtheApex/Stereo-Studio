/** Shader authoring runs during publication. Slot names resolve to offsets. */
import {checkFilters,type FilterMap,type Kernel} from './filters.js'
import type {Contracts,RasterLibrary} from './raster.js'
import type {Ease,UniformInput} from '../generated/wire.js'
import {checkStageInput} from '../generated/checks.cjs'
import {checkRecord} from '../record.js'
export type Float2=readonly [number,number]
export type Float3=readonly [number,number,number]
export type Float4=readonly [number,number,number,number]
export type Value=number|Float2|Float3|Float4
type Width<V extends Value>=V extends number?number:V extends Float2?Float2:V extends Float3?Float3:Float4
type Key<V extends Value>={t:number;value:V;ease?:Ease}
export interface UniformCurve<V extends Value> {readonly keys:readonly Key<V>[]}
export function animate<const V extends Value>(initial:V,...keys:readonly Key<NoInfer<Width<V>>>[]):UniformCurve<Width<V>>{
    return {keys:[{t:0,value:initial as V & Width<V>},...keys]}
}
type Uniform=Value|UniformCurve<Value>
function isCurve(value:Uniform):value is UniformCurve<Value>{
    return typeof value==='object'&&value!==null&&!Array.isArray(value)&&'keys' in value
}
type Params=Readonly<Record<string,Uniform>>
export type Slot<V extends Value>={readonly slot:string;readonly width:V extends readonly number[]?V['length']:1}
type Sample<U>=U extends UniformCurve<infer V>?Width<V>:U extends Value?Width<U>:never
type Access<P extends Params>={readonly [K in keyof P]:Slot<Sample<P[K]>>}
type ScalarMap={float:number;float2:Float2;float3:Float3;float4:Float4;uint:number;bool:boolean}
type Primitive=keyof ScalarMap
type SlotMap={Slot1:number;Slot2:Float2;Slot3:Float3;Slot4:Float4}
type Parameter=Primitive|keyof SlotMap|`${Primitive}[${number}]`
type Argument<T extends Parameter>=T extends `${infer E extends Primitive}[${number}]`?readonly ScalarMap[E][]:
    T extends keyof SlotMap?Slot<SlotMap[T]>:T extends 'bool'|'uint'?ScalarMap[T]:T extends Primitive?ScalarMap[T]|Slot<Extract<ScalarMap[T],Value>>:never

/** Generated from compiler reflection. A project cannot supply source text here. */
export type Entry<S extends 'surface'|'finish'|'filter'|'coverage'>={
    readonly source:string;readonly entry:string;readonly stage:S
    readonly params:Readonly<Record<string,Parameter>>
    readonly inputs:readonly string[];readonly output:string;readonly reads:readonly string[]
}
export type Bindings<E extends Entry<'surface'|'finish'|'filter'|'coverage'>>=
    keyof E['params'] extends never?Readonly<Record<string,never>>:
        {readonly [K in keyof E['params']]:Argument<E['params'][K]>}
export type Invocation<S extends 'surface'|'finish'|'filter'|'coverage'>={
    readonly program:Entry<S>;readonly values:Readonly<Record<string,unknown>>
    readonly coverage?:Invocation<'coverage'>
}
export function bind<const E extends Entry<'surface'|'finish'|'coverage'>>(program:E,
        values:Bindings<NoInfer<E>>):Invocation<E['stage']>{
    return {program,values}
}
/** Supply a mask function to a surface requesting SurfaceCoverage. */
export function masked(layer:Invocation<'surface'>,coverage:Invocation<'coverage'>):Invocation<'surface'>{
    if(!layer.program.reads.includes('SurfaceCoverage'))throw new Error('Surface does not accept a mask')
    return {...layer,coverage}
}
export type Layout=UniformInput
type Programs={
    surface?:readonly Invocation<'surface'>[]
    finish?:Invocation<'finish'>
    filters?:Readonly<Record<string,Invocation<'filter'>>>
}
type PlanData={version:1;params:Layout[]}&(
    {programs:Programs;module?:never}|{module:string;programs?:never}
)
export type ShaderPlan=PlanData&{filters?:FilterMap}

/** Named parameters use animation slots. Literal arguments specialize the program. */
export function shading<const P extends Params,const D extends RasterLibrary={}>(params:P,
    setup:(slots:Access<P>)=>{
        surface?:Invocation<'surface'>;finish?:Invocation<'finish'>;filters?:D
    }):PlanData&{readonly filters:Contracts<D>}{
    const fields:Record<string,unknown>=Object.create(null)
    const layout=Object.entries(params).map(([name,v]):Layout=>{
        const track:readonly Key<Value>[]=isCurve(v)?v.keys:[{t:0,value:v}]
        const keys=track.map(k=>({t:k.t,value:typeof k.value==='number'?[k.value]:[...k.value],ease:k.ease??'smooth'}))
        const width=keys[0]?.value.length??0
        fields[name]={slot:name,width}
        return {name,width,keys}
    })
    const {surface,finish,filters}=setup(fields as Access<P>)
    const programs:Programs={surface:surface?[surface]:undefined,finish}
    const plan:ShaderPlan={version:1,params:layout,programs}
    const signatures:Record<string,Kernel>=Object.create(null)
    if(filters){
        const passes:Record<string,Invocation<'filter'>>=Object.create(null)
        for(const [name,pass] of Object.entries(filters)){
            const {inputs,output,divisor}=pass
            signatures[name]={name,inputs,output,divisor}
            passes[name]=pass.call
        }
        plan.filters=signatures
        programs.filters=passes
    }
    checkShader(plan,3600)
    if(!filters)Object.defineProperty(plan,'filters',{value:signatures,enumerable:false})
    return plan as typeof plan&{readonly filters:Contracts<D>}
}

/** Compose independent programs without exposing or rewriting their source. */
export function prependSurface(plan:ShaderPlan,layer:Invocation<'surface'>):ShaderPlan{
    if(!plan.programs?.surface?.length)throw new Error('Expected a composable surface')
    return {...plan,programs:{...plan.programs,surface:[layer,...plan.programs.surface]}}
}
export function withFilters<const M extends FilterMap,const D extends RasterLibrary>(
        base:PlanData&{readonly filters:M},filters:D):PlanData&{readonly filters:M&Contracts<D>}{
    if(!base.programs)throw new Error('Expected a composable shader')
    for(const name of Object.keys(filters))if(Object.hasOwn(base.filters,name))throw new Error('Duplicate filter '+name)
    const addition=shading({},()=>({filters}))
    return {...base,filters:{...base.filters,...addition.filters},
        programs:{...base.programs,filters:{...base.programs.filters,...addition.programs?.filters}}}
}
export function checkShader(plan:ShaderPlan,duration:number){
    checkRecord(checkStageInput,{version:plan.version,params:plan.params},'shading')
    const names=new Set<string>()
    for(const field of plan.params){
        if(/^\d/.test(field.name)||names.has(field.name))throw new Error('Invalid shader parameter '+field.name)
        names.add(field.name)
        if(field.keys[0]?.t!==0)throw new Error('Expected a shader value at zero')
        let prev=-1
        for(const key of field.keys){
            const at=Math.fround(key.t)
            if(at<=prev||key.t>duration||key.value.length!==field.width)
                throw new Error('Invalid shader key '+field.name)
            prev=at
        }
    }
    if(plan.filters!==undefined)checkFilters(plan.filters)
    if('sources' in plan)throw new Error('Inline shader source is unsupported')
    if(plan.programs){
        const {surface,finish,filters={}}=plan.programs
        const symbols=Object.keys(plan.filters??{})
        if(Object.keys(filters).length!==symbols.length||!symbols.every(n=>Object.hasOwn(filters,n)))
            throw new Error('Missing or surplus filter program')
        for(const name of symbols){
            const shader=filters[name]!.program,k=plan.filters![name]!
            if(shader.stage!=='filter'||shader.output!==k.output||shader.inputs.length!==k.inputs.length||
               !shader.inputs.every((type,index)=>k.inputs[index]===type))
                throw new Error('Incompatible filter program '+name)
        }
        if(plan.module!==undefined||!(surface?.length||finish||symbols.length)||
            (surface&&(!Array.isArray(surface)||surface.some(fn=>fn.program.stage!=='surface')))||
            (finish&&finish.program.stage!=='finish'))
            throw new Error('Invalid shader programs')
    }else if(typeof plan.module!=='string'||!/^[0-9a-f]{64}$/.test(plan.module))throw new Error('Invalid shader module')
}
