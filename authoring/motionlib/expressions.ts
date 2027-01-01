import {type ScalarKey,type ScalarTrack,type RigDescription,type RigMorph,type FingerTarget,type Ease}
    from '../sdk.js'

const targets=['eyeBlinkRight','eyeBlinkLeft','eyeLookX','eyeLookY','browRaiseRight','browRaiseLeft',
    'browPinch','cheekLift','mouthSmileRight','mouthSmileLeft','jawOpen','mouthPucker','mouthWide',
    'mouthClose','mouthUpperUp','mouthLowerDown'] as const
export type Muscle=typeof targets[number]
type Pose=Partial<Record<Muscle,number>>
export type Cue={at:number;attack:number;hold:number;release:number;pose:Pose}
export interface FaceOptions<R extends RigDescription> {
    channels?:Partial<Record<Muscle,RigMorph<R>>>
    hz?:number
}
export const expression=(at:number,pose:Pose,attack=.22,hold=.32,release=.30):Cue=>
    ({at,pose,attack,hold,release})
export function blink(at:number,duration=.19,lag=.007):Cue[] {
    return [expression(at,{eyeBlinkRight:1},.30*duration,.10*duration,.60*duration),
            expression(at+lag,{eyeBlinkLeft:1},.32*duration,.09*duration,.59*duration)]
}
export const glance=(at:number,x:number,y:number,hold=.48):Cue=>
    expression(at,{eyeLookX:x,eyeLookY:y},.075,hold,.126)
export function smile(at:number,amount=.55,hold=.65,asymmetry=.06):Cue {
    return expression(at,{mouthSmileLeft:amount+asymmetry,mouthSmileRight:amount-asymmetry,
        cheekLift:amount*.73},.32,hold,.43)
}

// A small, editable viseme palette. Each cue follows an author-supplied clock.
// The SDK makes no inference from text or audio during runtime.
export const visemes={
    A:{jawOpen:.57,mouthWide:.16,mouthUpperUp:.14},
    E:{jawOpen:.29,mouthWide:.53,mouthUpperUp:.26},
    I:{jawOpen:.21,mouthWide:.69,mouthSmileRight:.12,mouthSmileLeft:.12},
    O:{jawOpen:.49,mouthPucker:.71},
    U:{jawOpen:.245,mouthPucker:.90},
    MBP:{mouthClose:.84,mouthPucker:.19},
    FV:{mouthClose:.52,mouthLowerDown:.10,mouthUpperUp:.3},
    L:{jawOpen:.33,mouthLowerDown:.18},
    S:{jawOpen:.15,mouthWide:.37,mouthClose:.18}
} as const satisfies Record<string,Pose>
export type Viseme=keyof typeof visemes
export interface Syllable {at:number;duration:number;shape:Viseme;strength?:number}
export function speech(syllables:readonly Syllable[]):Cue[] {
    return syllables.map(({at,duration,shape,strength=1})=>{
        const pose:Pose={}
        for(const [key,value] of Object.entries(visemes[shape]))pose[key as Muscle]=value*strength
        return expression(at,pose,.33*duration,.22*duration,.45*duration)
    })
}
const smooth=(t:number)=>t*t*(3-2*t)
function envelope(c:Cue,time:number):number {
    const t=time-c.at
    if(t<=0||t>=c.attack+c.hold+c.release)return 0
    if(t<c.attack)return smooth(t/c.attack)
    if(t<=c.attack+c.hold)return 1
    return smooth(1-(t-c.attack-c.hold)/c.release)
}
const rounded=(n:number)=>Math.round(n*1e6)*1e-6
export function face<const R extends RigDescription>(rig:R,cues:readonly Cue[],
        options:NoInfer<FaceOptions<R>>={}):ScalarTrack<RigMorph<R>>[] {
    const hz=options.hz??60
    if(!(hz>=24&&hz<=240))throw new Error('invalid expression sample rate')
    const active=new Set<Muscle>()
    const times=new Set<number>([0])
    for(const c of cues) {
        if(!(c.at>=0&&c.attack>0&&c.hold>=0&&c.release>0&&
             c.at+c.attack+c.hold+c.release<=3600))throw new Error('invalid expression envelope')
        for(const [key,value] of Object.entries(c.pose)){
            if(!targets.includes(key as Muscle)||!Number.isFinite(value)||Math.abs(value)>2)
                throw new Error('unknown muscle or invalid weight '+key)
            active.add(key as Muscle)
        }
        for(const [t,length] of [[c.at,c.attack],[c.at+c.attack+c.hold,c.release]] as const) {
            const n=Math.ceil(hz*length)
            for(let i=0;i<=n;++i)times.add(rounded(t+i/n*length))
        }
    }
    const sorted=[...times].sort((a,b)=>a-b)
    const curves=new Map<Muscle,ScalarKey[]>()
    for(const key of active)curves.set(key,[])
    for(const t of sorted){
        const values:Pose={}
        for(const c of cues) {
            const blend=envelope(c,t)
            if(!blend)continue
            for(const [id,weight] of Object.entries(c.pose)){
                const target=id as Muscle
                values[target]=(values[target]??0)+weight*blend
            }
        }
        // Do not stretch a painted iris through a closed lid.
        const visible=1-Math.min(1,Math.max(values.eyeBlinkLeft??0,values.eyeBlinkRight??0))
        for(const eye of ['eyeLookX','eyeLookY'] as const)values[eye]=(values[eye]??0)*visible
        for(const [key,keys] of curves) {
            const v=values[key]??0
            const value=rounded(Math.max(-1,Math.min(1,v)))
            if(keys.length>=2&&keys.at(-1)!.value===value&&keys.at(-2)!.value===value)keys.pop()
            keys.push({t,value,ease:'linear'})
        }
    }
    const output:ScalarTrack<RigMorph<R>>[]=[]
    for(const [key,keys] of curves){
        const target=options.channels?.[key]??key
        if(!rig.morphs?.includes(target))throw new Error('missing inspected morph or channel mapping '+target)
        output.push({target,keys})
    }
    return output
}

export type Fingers=readonly [number,number,number,number,number]
export const grips={
    open:[0,0,0,0,0],relaxed:[.19,.13,.21,.28,.32],pinch:[.94,.72,.29,.31,.37],
    point:[.63,.025,.78,.83,.89],fist:[.93,.94,1,1,.96],hold:[.84,.59,.63,.65,.68]
} as const satisfies Record<string,Fingers>
export interface Gesture {t:number;pose:keyof typeof grips|Fingers;ease?:Ease}
export function hand(side:'left'|'right',gestures:readonly Gesture[]):ScalarTrack<FingerTarget>[] {
    const digit=['thumb','index','middle','ring','little'] as const
    return digit.map((name,i)=>({
        target:`${side}.${name}`,
        keys:gestures.map(({t,pose,ease})=>({
            t,value:(typeof pose==='string'?grips[pose]:pose)[i]!,ease
        }))
    }))
}
