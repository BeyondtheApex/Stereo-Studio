import {keyframes,parallel,type Motion,type Vec3,type Quat,type Ease} from '../sdk.js'

type Side='left'|'right'
type PalmLane<S extends Side>=`actor.${S}${'Weight'|'RotationWeight'|'Hand'|'Rotation'}`
export type Placement={
    /** Centre of the palm in world metres. */
    readonly at:Vec3
    /** Finger direction. Its length has no effect. */
    readonly along:Vec3
    /** Outward normal of the supporting surface, pointing toward the hand. */
    readonly normal:Vec3
}
type PoseKey=Placement&{
    readonly t:number
    readonly reach:number
    readonly turn?:number
    readonly ease?:Ease
}
/** A keyed grip owns all fingers, including a deliberately open hand. */
export type PalmKey=PoseKey&{readonly grip:number}
export type FreePalmKey=PoseKey&{readonly grip?:never}
type Row<T>=readonly [T,...T[]]
const unit=(v:Vec3):Vec3=>{
    const n=Math.hypot(...v)
    if(!Number.isFinite(n)||n<1e-7)throw new Error('Palm directions must be finite, nonzero and independent')
    return [v[0]/n,v[1]/n,v[2]/n]
}
const cross=([x,y,z]:Vec3,[u,v,w]:Vec3):Vec3=>[y*w-z*v,z*u-x*w,x*v-y*u]
/** +Y points along the fingers. +Z faces into the supporting surface.
 *  Remove the component of the surface normal parallel to the fingers.
 *  Use the largest diagonal when trace is small, including 180° turns. */
export function palmOrientation(along:Vec3,normal:Vec3):Quat{
    const y=unit(along),x=unit(cross(unit(normal),y)),z=cross(x,y)
    const tr=x[0]+y[1]+z[2]
    const q:Quat=tr>0?[y[2]-z[1],z[0]-x[2],x[1]-y[0],1+tr]:
        x[0]>=y[1]&&x[0]>=z[2]?[1+x[0]-y[1]-z[2],x[1]+y[0],x[2]+z[0],y[2]-z[1]]:
        y[1]>=z[2]?[x[1]+y[0],1+y[1]-x[0]-z[2],y[2]+z[1],z[0]-x[2]]:
        [x[2]+z[0],y[2]+z[1],1+z[2]-x[0]-y[1],x[1]-y[0]]
    const k=1/Math.hypot(...q)
    return [q[0]*k,q[1]*k,q[2]*k,q[3]*k]
}

/** Omit grip on every key to leave digits available to a surface or another track. */
export function placePalm<const S extends Side,const K extends Row<PalmKey>|Row<FreePalmKey>>(channel:S,keys:K){
    type Lanes=PalmLane<S>|(K extends Row<PalmKey>?`actor.${S}Grip`:never)
    const side=channel as Side
    const free=keys[0].grip===undefined
    if(keys.some(k=>(k.grip===undefined)!==free))throw new Error('Set grip on all palm keys or omit it on all keys')
    const map=<T>(sample:(key:PalmKey|FreePalmKey)=>T)=>keys.map(k=>({t:k.t,value:sample(k),ease:k.ease}))
    const pose=parallel(
        keyframes(`actor.${side}Hand`,map(k=>k.at)),
        keyframes(`actor.${side}Rotation`,map(k=>palmOrientation(k.along,k.normal))),
        keyframes(`actor.${side}Weight`,map(k=>k.reach)),
        keyframes(`actor.${side}RotationWeight`,map(k=>k.turn??k.reach)))
    const motion=free?pose:parallel(pose,keyframes(`actor.${side}Grip`,map(k=>k.grip!)))
    return motion as Motion<Lanes>
}

/** Times are seconds on this performer's local animation clock. */
export type FingerWindow={
    /** Begin curling from the free pose. */
    readonly from:number
    /** Reach full influence, hold until release, then relax by open. */
    readonly closed:number
    readonly release:number
    readonly open:number
    /** Additional multiplier for the active reach's surface.fingers. */
    readonly strength?:number
}

/** A single ordinary curve. Can be combined with placePalm and per-finger authoring. */
export function fingerWindows<const S extends Side>(side:S,windows:Row<FingerWindow>):Motion<`actor.${S}FingerFit`>{
    const keys:{t:number;value:number}[]=[]
    for(const {from,closed,release,open,strength=1} of windows){
        const prev=keys.at(-1)?.t
        if(!(from>=0&&from<closed&&closed<=release&&release<open&&(prev===undefined||prev<=from)))
            throw new Error('Expected ordered, non-overlapping finger windows')
        if(from!==prev)keys.push({t:from,value:0})
        keys.push({t:closed,value:strength})
        if(release!==closed)keys.push({t:release,value:strength})
        keys.push({t:open,value:0})
    }
    const channel:`actor.${Side}FingerFit`=`actor.${side}FingerFit`
    return keyframes(channel,keys) as Motion<`actor.${S}FingerFit`>
}
