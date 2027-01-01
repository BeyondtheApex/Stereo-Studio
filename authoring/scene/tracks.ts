import type {Ease,Position as Vec3,Quaternion as Quat} from '../generated/wire.js'
import {EaseValues,properties,limits} from '../generated/properties.js'
import {checkPropertyTrackInput} from '../generated/checks.cjs'
import {checkRecord} from '../record.js'
import {choice,ensure,range,vector} from './validate.js'

export type Target=keyof typeof properties
export type PropertyId<K extends Target=Target>=(typeof properties)[K]['id']
export function propertyId<K extends Target>(target:K):PropertyId<K>{
    ensure(Object.hasOwn(properties,target),'unknown track target '+target)
    return properties[target].id
}
type Kind<K extends Target>=(typeof properties)[K]['kind']
export type Value<K extends Target>=K extends Target ?
    Kind<K> extends 'bool'? boolean : Kind<K> extends 'vec3'? Vec3 :
    Kind<K> extends 'quat'? Quat : number : never
type Curve<K extends Target>=Kind<K> extends 'bool'?'step':Ease
export type Key<K extends Target>={t:number; value:Value<K>; ease?:Curve<K>}
export type Track={ [K in Target]:{target:K; keys:Required<Key<K>>[]} }[Target]
type LooseKey={t:number; value:Value<Target>; ease:Ease}
type LooseTrack={target:Target;keys:LooseKey[]}
type UnitLiteral<V>=V extends number ? number extends V ? V :
    `${V}` extends '0'|'1'|`0.${string}`|`${number}e-${number}` ? V : never : never
type Checked<K extends Target,V>=Kind<K> extends 'unit'?UnitLiteral<V>:V

export function checkedValue(target: Target,val:unknown):Value<Target>{
    ensure(Object.hasOwn(properties,target),'unknown track target '+target)
    const spec=properties[target]
    if(spec.kind==='bool'){ensure(typeof val==='boolean',target+' needs a boolean');return val}
    if(spec.kind==='vec3') {
        vector(val,3,spec.min,spec.max,target)
        if(spec.minLength>0)ensure(Math.hypot(...val)>spec.minLength,target+' must be nonzero')
        return [val[0]!,val[1]!,val[2]!]
    }
    if(spec.kind==='quat'){
        vector(val,4,spec.min,spec.max,target)
        const len=Math.hypot(...val)
        ensure(len>spec.minLength,target+' cannot be a zero quaternion')
        return [val[0]!/len,val[1]!/len,val[2]!/len,val[3]!/len]
    }
    range(val,spec.min,spec.max,target)
    return val
}

export function canonicalTrack(track:LooseTrack,duration:number):Track {
    const {target,keys}=track
    ensure(Object.hasOwn(properties,target),'unknown track '+target)
    checkRecord(checkPropertyTrackInput,track as unknown,'tracks/'+target)
    let prev=-1
    const result=keys.map(k=>{
        range(k.t,0,duration,target+'.t')
        ensure(Math.fround(k.t)>prev,target+' keys must increase strictly after float conversion')
        prev=Math.fround(k.t)
        choice(k.ease,properties[target].kind==='bool'?['step']:EaseValues,target+'.ease')
        return {t:k.t,value:checkedValue(target,k.value),ease:k.ease}
    })
    return {target,keys:result} as Track
}

// Motion programs store flat tracks only. Sequence joins equal endpoints once,
// holds across gaps, and diagnoses jumps rather than silently overwriting keys.
export interface Motion<K extends Target=Target> {
    readonly duration:number
    readonly tracks:readonly (Track&{target:K})[]
}
export function keyframes<K extends Target>(target:K,keys:readonly Key<NoInfer<K>>[]):Motion<K> {
    ensure(Object.hasOwn(properties,target),'unknown track '+target)
    const fallback:Ease=properties[target].kind==='bool'?'step':'smooth'
    const normalized=keys.map(k=>({t:k.t,value:k.value,ease:k.ease??fallback}))
    const track=canonicalTrack({target,keys:normalized},3600) as Track&{target:K}
    return {duration:track.keys.at(-1)!.t,tracks:[track]}
}
export function tween<K extends Target,const A extends Value<NoInfer<K>>,const B extends Value<NoInfer<K>>>(
    target:K,options:{from:A&Checked<K,A>;to:B&Checked<K,B>;duration:number;ease?:Curve<NoInfer<K>>}
):Motion<K> {
    range(options.duration,.000001,3600,'tween.duration')
    return keyframes(target,[
      {t:0,value:options.from,ease:options.ease},
      {t:options.duration,value:options.to,ease:'step'}
    ])
}
export function bake<K extends Target>(target:K,options:{
    duration:number;hz:number;sample:(seconds:number,progress:number)=>Value<NoInfer<K>>
}):Motion<K> {
    const {duration,hz,sample}=options
    range(duration,.000001,3600,'bake.duration')
    range(hz,.001,1000,'bake.hz')
    const count=Math.ceil(duration*hz)
    ensure(count<limits.maxKeys,'bake would exceed '+limits.maxKeys+' keys')
    const ease=(properties[target].kind==='bool'?'step':'linear') as Curve<K>
    return keyframes(target,Array.from({length:count+1},(_,i)=>{
        const t=Math.min(i/hz,duration)
        return {t,value:sample(t,t/duration),ease}
    }))
}
export function hold(duration:number):Motion<never> {
    range(duration,0,3600,'hold.duration')
    return {duration,tracks:[]}
}
export function parallel<const T extends Motion[]>(...parts:T):Motion<T[number]['tracks'][number]['target']>
export function parallel(...parts:Motion[]):Motion{
    const owners=new Set<Target>()
    const tracks:Track[]=[]
    let duration=0
    for(const part of parts) {
        duration=Math.max(duration,part.duration)
        for(const track of part.tracks){
            ensure(!owners.has(track.target),'parallel has multiple writers for '+track.target)
            owners.add(track.target)
            tracks.push(track)
        }
    }
    return {duration,tracks}
}
/** Re-author whole tracks of a reusable motion. Preserve duration, empty
 * holds and untouched tracks. Simultaneous replacement writers must agree
 * on a single owner for each property, just as in parallel(). */
export function overrideTracks<K extends Target,const T extends Motion[]>(
    base:Motion<K>,...parts:T
):Motion<K|T[number]['tracks'][number]['target']>
export function overrideTracks(base:Motion,...parts:Motion[]):Motion{
    const edits=parallel(...parts)
    const replaced=new Set(edits.tracks.map(t=>t.target))
    return {duration:Math.max(base.duration,edits.duration),
        tracks:[...base.tracks.filter(t=>!replaced.has(t.target)),...edits.tracks]}
}
export function sequence<const T extends Motion[]>(...parts:T):Motion<T[number]['tracks'][number]['target']>
export function sequence(...parts:Motion[]):Motion {
    let duration=0
    const result=new Map<Target,LooseKey[]>()
    for(const part of parts) {
        for(const {target,keys} of part.tracks) {
            const list=result.get(target)??[]
            const shifted=keys.map(k=>({...k,t:k.t+duration}))
            const last=list.at(-1)
            if(last) {
                const next=shifted[0]!
                if(Math.abs(last.t-next.t)<1e-9){
                    ensure(JSON.stringify(last.value)===JSON.stringify(next.value),
                           target+' sequence boundary is ambiguous, add an explicit step before changing values')
                    list.pop()
                }else last.ease='step'
            }
            list.push(...shifted)
            result.set(target,list)
        }
        duration+=part.duration
    }
    range(duration,0,3600,'sequence.duration')
    return {duration,tracks:Array.from(result,([target,keys])=>canonicalTrack({target,keys},duration))}
}
