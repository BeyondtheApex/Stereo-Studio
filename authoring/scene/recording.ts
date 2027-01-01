import type {InputTake,RecordedPoll} from '../generated/wire.js'
import type {Quaternion as Quat,Position as Vec3} from '../generated/wire.js'
import {schedule,type Sequence,type HandSample,type InputTrack,type Lease} from './sequence.js'

export type Side='left'|'right'
type TracePose=Omit<HandSample,'at'|'recordedAt'>&{targeted:boolean;owner?:string;timestamp?:number}
type InputRow={kind:'input'|'sample_input'|'fixed_input';epoch:number;transport:number;independent?:boolean;tick?:number;left:TracePose;right:TracePose}
type Observation={kind:'observed_input';epoch:number;rate:number;poll:RecordedPoll}
export type Recording={left:InputTrack;right:InputTrack;inputTake?:InputTake}
type Resample={epoch?:number;sampling?:InputTrack['sampling'];until?:number}

/** Parse selected controls, including offscreen shutter samples, from a native
 * JSONL trace. Skipped XR displays contain observations only. Buttons never
 * interpolate or cross a reset. */
export function recording(text:string,{epoch=1,sampling='hold',until}:Resample={}):Recording{
    if(!Number.isSafeInteger(epoch)||epoch<1)throw new Error('Invalid epoch')
    // The solver can retire a step after a display with a later transport
    // time. Never merge those levels by log arrival order. Offline shutters
    // still have one ordered stream including their presentation samples.
    const displayed:InputRow[]=[],solved:InputRow[]=[],observations:RecordedPoll[]=[]
    let rate:number|undefined
    for(const line of text.split(/\r?\n/)){
        if(!line.trim())continue
        const r=JSON.parse(line) as InputRow|Observation
        if(r.kind==='observed_input'){
            if(r.epoch!==epoch)continue
            if(rate!==undefined&&rate!==r.rate)throw new Error('Changed input recording rate')
            rate=r.rate
            observations.push(r.poll)
            continue
        }
        if((r.kind!=='input'&&r.kind!=='sample_input'&&r.kind!=='fixed_input')||r.epoch!==epoch)continue
        const independent=r.kind==='fixed_input'&&r.independent===true
        const rows=independent?solved:displayed
        const t=r.transport,prev=rows[rows.length-1]
        if(!Number.isFinite(t)||t<0||t>3600||(prev&&prev.transport>t+1e-9))throw new Error('Nonmonotonic input trace')
        if(independent&&(!Number.isSafeInteger(r.tick)||r.tick!==solved.length+1||(prev&&t<=prev.transport)))
            throw new Error('Missing or duplicate independent solver input')
        if(!independent&&prev&&Math.abs(prev.transport-t)<=1e-9)rows.pop()
        rows.push(r)
    }
    if(!displayed.length&&!solved.length)throw new Error('Missing input epoch '+epoch)
    const last=Math.max(displayed[displayed.length-1]?.transport??0,solved[solved.length-1]?.transport??0)
    const end=until??Math.min(3600,last+.00001)
    if(!Number.isFinite(end)||end>3600||end<=last)
        throw new Error('Recording ends before its last sample')
    const read=(side:Side):InputTrack=>{
        const rows=side==='right'&&solved.length?solved:displayed
        const replay:HandSample[]=[],ownership:Lease[]=[]
        let active:Lease|undefined
        for(const r of rows){
            if(side==='left'&&r.kind==='fixed_input')continue
            const p=r[side],at=r.transport
            if(typeof p?.targeted!=='boolean')throw new Error('Missing '+side+' hand at '+at)
            const owner=p.targeted?'replay':p.owner==='unavailable'?'unavailable':'timeline'
            if(active?.owner!==owner){
                if(active)active.until=at
                active={at,until:end,owner}
                ownership.push(active)
            }
            if(!p.targeted)continue
            const key:HandSample={at,position:p.position,grip:p.grip,weight:p.weight??1,cancelled:p.cancelled??false}
            if(p.timestamp!==undefined&&p.timestamp!==at)key.recordedAt=p.timestamp
            if(p.rotation)key.rotation=p.rotation
            replay.push(key)
        }
        return replay.length?{ownership,replay,sampling}:{ownership}
    }
    const result:Recording={left:read('left'),right:read('right')}
    if(observations.length){
        const clock=rate
        if(!clock||solved.some((row,i)=>Math.abs(row.transport-(i+1)/clock)>1e-9))
            throw new Error('Inconsistent fixed clock in recording')
        // A final poll can still be pending when playback stops. Its first
        // eligible tick has no completed state and must not be replayed.
        const ticks=solved.length
        if(observations.some(o=>!Number.isSafeInteger(o.tick)||o.tick>ticks+1))
            throw new Error('Unrelated recording step')
        const inputTake:InputTake={version:1,rate:clock,ticks,observations:observations.filter(o=>o.tick<=ticks)}
        schedule({inputTake})
        result.inputTake=inputTake
    }
    return result
}

/** An independent take replays observed source packets through the original
 * lease and event rules. The two resolved tracks remain available for edits.
 * A selected-pose recording replaces the authored tracks directly. */
export function bindRecording(base:Sequence|undefined,take:Recording){
    if(take.inputTake)return schedule({...base,inputTake:take.inputTake})
    const {ownership,replay,sampling,left,inputTake,...common}=base??{}
    return schedule({...common,...take.right,left:take.left})
}

export function gesture(at:number,position:Vec3,options:{rotation?:Quat;grip?:boolean;weight?:number}={}):HandSample{
    return {at,position,grip:options.grip??false,rotation:options.rotation,weight:options.weight??1}
}
/** Authored strokes may explicitly opt into pose interpolation. */
export function stroke(replay:readonly HandSample[],until:number):InputTrack{
    const at=replay[0]?.at
    if(at===undefined||until<=replay[replay.length-1]!.at)throw new Error('Invalid gesture interval')
    return {ownership:[{at,until,owner:'replay'}],replay,sampling:'linear'}
}
