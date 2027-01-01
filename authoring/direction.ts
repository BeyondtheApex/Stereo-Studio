/** Late-bound targets are resolved from the current sample after locomotion.
 * All cue times use the film animation clock, not a role's local clip time. */
import type {Quat,Vec3} from './sdk.js'

import type {HandSide,LandmarkId,ReachInput,FitInput} from './generated/wire.js'
import {checkDirectionInput,checkAnchorInput} from './generated/checks.cjs'
import {checkRecord} from './record.js'

export type Hand=HandSide
export type Landmark=LandmarkId
type PalmPoint=`${Hand}${'Hand'|'Wrist'}`
type Placement<Default extends boolean>=
    {point:PalmPoint;space?:'palm'|'world'|'actor'}|
    (Default extends true?{point?:Exclude<Landmark,PalmPoint>;space?:'world'|'actor'}:
                          {point:Exclude<Landmark,PalmPoint>;space?:'world'|'actor'})
export type ActorAnchor<A extends string=string>={actor:A;body?:never;offset?:Vec3}&Placement<false>
export type BodyAnchor<B extends string=string>={body:B;actor?:never;point?:never;space?:'body'|'world';offset?:Vec3}
export type Anchor<A extends string=string,B extends string=string>=ActorAnchor<A>|BodyAnchor<B>
export type GazePlacement=Placement<true>
type Span=Pick<ReachInput,'start'|'end'|'weight'|'fadeIn'|'fadeOut'>
/** Fit the posed hand mesh against its target collider after IK.
 * Both distances are metres. No impulse is applied to the rigid body. */
export type SurfaceFit=Readonly<FitInput>
export type Reach<A extends string=string,B extends string=string>=Span&{
    actor:A;hand:Hand
    /** Relative to target.space. Omit to retain the authored wrist orientation. */
    rotation?:Quat
}&({target:BodyAnchor<B>;surface?:SurfaceFit}|{target:Anchor<A,B>;surface?:never})
export type Framing<A extends string=string,B extends string=string>=Span&{
    pivot?:Anchor<A,B>;second?:Anchor<A,B>;mix?:number
    focus?:Anchor<A,B>;convergence?:Anchor<A,B>
}
export type Direction<A extends string=string,B extends string=string>={
    reaches?:readonly Reach<A,B>[]
    framing?:readonly Framing<A,B>[]
}

/** Mirror a palm-to-palm contact. The gap includes both palm thicknesses. */
export function oppose<const A extends string,H extends Hand>(actor:A,hand:H,separation:number,
    {stagger=[0,0],tilt=0}:{stagger?:readonly [number,number];tilt?:number}={}){
    return {target:{actor,point:`${hand}Hand`,space:'palm',offset:[...stagger,separation]},
            rotation:[0,Math.cos(tilt/2),-Math.sin(tilt/2),0]} as const satisfies Pick<Reach<A>,'target'|'rotation'>
}

function requireThat(ok:unknown,label:string):asserts ok{
    if(!ok)throw new Error('Invalid direction '+label)
}
function span(c:Span,duration:number){
    const {fadeIn=0,fadeOut=0}=c
    requireThat(c.end<=duration&&c.end>c.start&&fadeIn+fadeOut<=c.end-c.start+1e-9,'interval')
}
export function checkAnchor(a:Anchor,names:Set<string>,bodies?:ReadonlySet<string>){
    checkRecord(checkAnchorInput,a as unknown,'direction/anchor')
    const {space='world'}=a
    if(a.body!==undefined){
        requireThat(!('actor' in a)&&!('point' in a),'fields on body target')
        requireThat(bodies?.has(a.body),'body')
        requireThat(space==='world'||space==='body','body space')
    }else{
        requireThat(!('body' in a)&&names.has(a.actor)&&a.point!==undefined,'landmark')
        requireThat(space==='world'||space==='actor'||(space==='palm'&&/(Hand|Wrist)$/.test(a.point)),'space')
    }
}
function checkReaches(reaches:readonly Reach[],names:Set<string>,duration:number,bodies:ReadonlySet<string>|undefined,assist:ReadonlySet<string>){
    const events:{t:number;begin:boolean;arm:string;group:string;depends:string}[]=[]
    for(const r of reaches){
        span(r,duration)
        requireThat(names.has(r.actor),'source hand')
        checkAnchor(r.target,names,bodies)
        if(r.surface!==undefined){
            requireThat(r.target.body!==undefined,'surface body')
        }
        if(r.rotation!==undefined){
            const q=r.rotation
            requireThat(Array.isArray(q)&&q.length===4&&q.every(Number.isFinite)&&
                        Math.abs(Math.hypot(...q)-1)<.001,'relative orientation')
        }
        const arm=r.actor+'.'+r.hand
        const target=/^(left|right)(Hand|Wrist|Elbow)$/.exec(r.target.point??'')
        const group=assist.has(r.actor)?r.actor:arm
        const upper=target||r.target.point==='eyes'||r.target.point?.endsWith('Shoulder')
        const follows=upper&&r.target.actor!==undefined&&assist.has(r.target.actor)
        const depends=follows?r.target.actor!:target?r.target.actor+'.'+target[1]:''
        events.push({t:r.start,begin:true,arm,group,depends},{t:r.end,begin:false,arm,group,depends})
    }
    // Endpoints are half-open. A leads B in one interval and B may lead A
    // in the next. Reject only cycles active in the same interval.
    events.sort((a,b)=>a.t-b.t||Number(a.begin)-Number(b.begin))
    const active=new Map<string,Map<string,string>>()
    for(const e of events){
        const group=active.get(e.group)??new Map<string,string>()
        if(!e.begin){group.delete(e.arm);continue}
        requireThat(!group.has(e.arm),'overlapping reach on '+e.arm)
        // A coupled actor has up to two outgoing dependencies. Check only
        // newly introduced paths. Each active group is visited at most once.
        const seen=new Set<string>()
        const visit=(dep:string)=>{
            if(!dep||seen.has(dep))return
            requireThat(dep!==e.group,'cyclic hand targets at '+e.t)
            seen.add(dep)
            active.get(dep)?.forEach(visit)
        }
        visit(e.depends)
        group.set(e.arm,e.depends)
        active.set(e.group,group)
    }
}
export function checkDirection(d:Direction,names:Set<string>,duration:number,bodies?:ReadonlySet<string>,assist:ReadonlySet<string>=new Set()){
    checkRecord(checkDirectionInput,d as unknown,'direction')
    const {reaches=[],framing=[]}=d
    checkReaches(reaches,names,duration,bodies,assist)
    let end=0
    for(const frame of framing){
        span(frame,duration)
        requireThat(frame.start>=end,'overlapping or unordered framing')
        end=frame.end
        requireThat(frame.pivot||frame.focus||frame.convergence,'empty framing')
        for(const a of [frame.pivot,frame.second,frame.focus,frame.convergence])if(a!==undefined)checkAnchor(a,names,bodies)
        if(frame.second!==undefined)requireThat(frame.pivot,'second requires a pivot')
        if(frame.mix!==undefined){
            requireThat(frame.second,'mix requires a second pivot')
        }
    }
}
