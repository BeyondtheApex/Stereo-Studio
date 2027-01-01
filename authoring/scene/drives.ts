import type {Quaternion as Quat,Position as Vec3} from '../generated/wire.js'

import type {DriveInput,DriveKeyInput} from '../generated/wire.js'
import {recordDefaults} from '../generated/properties.js'
import type {Input} from '../record.js'

// Refine the transport so a typed key always has at least one target.
export type DriveKey=Input<DriveKeyInput>&({position:Vec3}|{rotation:Quat})
/** Windows and keys use the selected clock. Zero force or torque releases
 * that channel. Forces are per world axis, torques are combined. */
export type Drive<T extends string=string> = Omit<Input<DriveInput>,'body'|'id'|'keys'>&{
    readonly body:T
    readonly keys:readonly DriveKey[]
}
export type DriveIR=Drive&Pick<Input<DriveInput>,'id'>
function scalar(a:number,lo:number,hi:number,label:string){
    if(!Number.isFinite(a)||a<lo||a>hi)throw new Error('Invalid drive '+label)
}
/** Relational checks after the generated world decoder has accepted each field. */
export function checkDrives(drives:readonly DriveIR[]){
    let keys=0
    const lanes=new Map<number,DriveIR[]>()
    const defaults=recordDefaults.DriveInput
    for(const d of drives){
        if(d.end<d.start+1.e-6)throw new Error('Empty drive window')
        const force=d.maxForce??defaults.maxForce,torque=d.maxTorque??defaults.maxTorque
        if(!force&&!torque)throw new Error('At least one drive channel must be active')
        if((keys+=d.keys.length)>65536)throw new Error('Invalid drive key count')
        let t=-1
        for(const k of d.keys){
            scalar(k.t,d.start,d.end,'key time')
            if(k.t<t+1.e-6)throw new Error('Drive keys must increase')
            if(force&&!k.position)throw new Error('Drive force requires a position')
            if(torque&&!k.rotation)throw new Error('Drive torque requires a rotation')
            if(k.rotation)scalar(Math.hypot(...k.rotation),.999,1.001,'rotation length')
            t=k.t
        }
        const track=lanes.get(d.id)??[]
        track.push(d);lanes.set(d.id,track)
    }
    for(const lane of lanes.values()){
        lane.sort((a,b)=>a.start-b.start)
        for(let i=1;i<lane.length;i++){
            if(lane[i]!.start<lane[i-1]!.end||(lane[i]!.clock??defaults.clock)!==(lane[0]!.clock??defaults.clock))
                throw new Error('Use disjoint windows on a single clock per driven body')
        }
    }
}

/** Sample a typed path at build time. The native solver samples these keys
 * at its fixed frequency. Include both endpoints even at non-integer rates. */
export function drivePath(start:number,end:number,hz:number,
    sample:(t:number,u:number)=>{position:Vec3;rotation?:Quat}|{rotation:Quat;position?:Vec3}):DriveKey[]{
    scalar(start,0,3600,'start');scalar(end,start+1e-6,3600,'end')
    scalar(hz,.01,1000,'bake rate')
    const count=Math.ceil((end-start)*hz)
    if(count>65535)throw new Error('Drive path exceeds key budget')
    return Array.from({length:count+1},(_,i)=>{
        const u=i/count,t=i===count?end:start+(end-start)*u
        return {...sample(t,u),t,ease:'linear'}
    })
}
