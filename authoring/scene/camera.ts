import {keyframes,parallel} from './tracks.js'
import type {Position as Vec3,Ease} from '../generated/wire.js'
export type ShotKey={
    readonly t:number
    readonly at:Vec3
    readonly yaw:number
    readonly pitch:number
    readonly distance:number
    readonly fov:number
    readonly focus?:number
    readonly convergence?:number
    readonly ease?:Ease
}
export function dolly<const K extends readonly [ShotKey,...ShotKey[]]>(path:K){
    const keys=<T>(f:(x:ShotKey)=>T)=>path.map(k=>({t:k.t,value:f(k),ease:k.ease??'smooth'}))
    return parallel(
        keyframes('camera.pivot',keys(k=>k.at)),
        keyframes('camera.yaw',keys(k=>k.yaw)),
        keyframes('camera.pitch',keys(k=>k.pitch)),
        keyframes('camera.distance',keys(k=>k.distance)),
        keyframes('camera.fov',keys(k=>k.fov)),
        keyframes('camera.convergence',keys(k=>k.convergence??k.distance)),
        keyframes('style.focus',keys(k=>k.focus??k.distance))
    )
}
