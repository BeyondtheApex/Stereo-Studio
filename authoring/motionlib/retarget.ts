import {skeleton,type Quat,type RigDescription,type RigJoint,type RigClip,type Skeleton,
    type LocalRotation,type ClipLayer,type RigMorph,type ScalarTrack} from '../sdk.js'

export type RestFrame={readonly rotation:Quat;readonly basis:Quat}
export interface InspectedRig extends RigDescription {
    readonly rest:Readonly<Record<string,RestFrame>>
    readonly height:number
}
export interface RetargetMap<A extends RigDescription,B extends RigDescription> {
    joints?:Partial<Record<RigJoint<A>,RigJoint<B>>>
    clips?:Partial<Record<RigClip<A>,RigClip<B>>>
    expressions?:Partial<Record<RigMorph<A>,RigMorph<B>>>
}
export function compose(a:Quat,b:Quat):Quat{
    const [x,y,z,w]=a,[i,j,k,s]=b
    const q=[w*i+x*s+y*k-z*j,w*j+y*s+z*i-x*k,w*k+z*s+x*j-y*i,w*s-x*i-y*j-z*k] as const
    const d=Math.hypot(...q)
    if(!Number.isFinite(d)||d<1e-8)throw new Error('invalid quaternion product')
    return [q[0]/d,q[1]/d,q[2]/d,q[3]/d]
}
const inverse=([x,y,z,w]:Quat):Quat=>[-x,-y,-z,w]

// Preserve a rest-relative change in the canonical Y-up facing frame. Source
// and destination bones may have different local axes and rest rotations.
export function remapRotation(q:Quat,from:RestFrame,to:RestFrame,additive=false):Quat {
    const source=additive?q:compose(inverse(from.rotation),q)
    const frame=compose(inverse(to.basis),from.basis)
    const delta=compose(compose(frame,source),inverse(frame))
    return additive?delta:compose(to.rotation,delta)
}

export function retarget<const A extends InspectedRig,const B extends InspectedRig>(
    from:A,to:B,spec:NoInfer<Skeleton<A>>,map:NoInfer<RetargetMap<A,B>>={}
) {
    function target(joint:RigJoint<A>):RigJoint<B> {
        const key=map.joints?.[joint]??joint
        if(!to.joints.includes(key))throw new Error('retarget needs a joint mapping for '+joint)
        return key
    }
    const bones:LocalRotation<B>[]=(spec.bones??[]).map(track=>{
        const joint=target(track.joint)
        if(track.space==='actor')return {...track,joint}
        const a=from.rest[track.joint],b=to.rest[joint]
        if(!a||!b)throw new Error('missing rest metadata for '+track.joint+' or '+joint)
        return {...track,joint,keys:track.keys.map(k=>({...k,value:remapRotation(k.value,a,b,track.mode==='additive')}))}
    })
    const clips:ClipLayer<B>[]=(spec.clips??[]).map(layer=>{
        const a=from.clips.find(c=>c.index===layer.clip||c.name===layer.clip)
        if(!a)throw new Error('missing source clip '+layer.clip)
        const selector=map.clips?.[layer.clip]??map.clips?.[a.name as RigClip<A>]??a.name
        const b=to.clips.find(c=>c.name===selector||c.index===selector)
        if(!b)throw new Error('retarget needs a companion clip for '+a.name)
        const ratio=a.duration>0?b.duration/a.duration:1
        return {...layer,clip:b.index,mask:layer.mask?.map(target),
            offset:(layer.offset??0)*ratio,speed:(layer.speed??1)*ratio}
    })
    const expressions:ScalarTrack<RigMorph<B>>[]|undefined=spec.expressions?.map(e=>{
        const name=map.expressions?.[e.target]??e.target
        if(!to.morphs?.includes(name))throw new Error('retarget needs an expression mapping for '+e.target)
        return {...e,target:name}
    })
    return skeleton(to,{clips,bones,expressions,fingers:spec.fingers,locomotion:spec.locomotion})
}
