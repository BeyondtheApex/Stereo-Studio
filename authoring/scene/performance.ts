import type {Recording,Side} from './recording.js'
import {schedule,type HandSample,type InputTrack,type Lease,type Sequence} from './sequence.js'

/** Trim a half-open interval [fromSeconds, untilSeconds) on the source transport.
 * Place the cut at atSeconds on the destination transport. speed is the number
 * of source seconds played per destination second. No coordinate conversion. */
export type HandClip={
    take:Recording
    fromSeconds:number
    untilSeconds:number
    atSeconds:number
    speed?:number
    /** A clip starting inside a squeeze must normally see a release first. */
    entryGrip?:'waitForRelease'|'asRecorded'
}

export type Performance={
    /** Replace only named lanes. Each lane contains consecutive or separated cuts. */
    left?:readonly HandClip[]
    right?:readonly HandClip[]
    /** Explicit authority in gaps, including before the first and after the last cut. */
    outside?:'unavailable'|'timeline'|'auto'
}

const eps=1e-9,limit=3600
function checkSeconds(t:number){
    if(!Number.isFinite(t)||t<0||t>limit)throw new Error('Clip time outside [0, 3600] seconds')
}

function firstAfter(samples:readonly HandSample[],t:number){
    let lo=0,hi=samples.length
    while(lo<hi){
        const mid=(lo+hi)>>>1
        if(samples[mid]!.at<=t+eps)lo=mid+1
        else hi=mid
    }
    return lo
}

/** Assemble one hand from recorded, zero-order-held inputs. Source timestamps
 * remain attached to poses, even after time shifts and speed changes. */
export function montage(side:Side,clips:readonly HandClip[],outside:Performance['outside']='unavailable'):InputTrack{
    if(!clips.length||clips.length>65536)throw new Error('Expected 1..65536 clips on '+side)
    if(!['unavailable','timeline','auto'].includes(outside))throw new Error('Invalid gap owner')
    const replay:HandSample[]=[],ownership:Lease[]=[]
    const validated=new Set<InputTrack>()
    let end=0
    function addLease(at:number,until:number,owner:Lease['owner']){
        if(until-at<=eps)throw new Error('Clip interval too short')
        const last=ownership.at(-1)
        if(last&&last.owner===owner&&last.until===at)last.until=until
        else ownership.push({at,until,owner})
        if(ownership.length>65536)throw new Error('Too many clip intervals')
    }
    for(const cut of clips){
        const {fromSeconds:from,untilSeconds:until,atSeconds:dest,speed=1,entryGrip='waitForRelease'}=cut
        checkSeconds(from);checkSeconds(until);checkSeconds(dest)
        if(!Number.isFinite(speed)||speed<=0||until-from<=eps)throw new Error('Invalid clip span or speed')
        if(entryGrip!=='waitForRelease'&&entryGrip!=='asRecorded')throw new Error('Invalid entry grip')
        if(dest<end-eps)throw new Error('Overlapping or unordered clips on '+side)
        const start=Math.abs(dest-end)<=eps?end:dest
        if(end<start)addLease(end,start,outside)
        const map=(t:number)=>start+(t-from)/speed
        end=map(until)
        checkSeconds(end)
        const track=cut.take[side]
        if(!track||!track.ownership?.length)throw new Error('Missing '+side+' recording')
        if(track.sampling==='linear')throw new Error('Use hold recordings for clip editing')
        if(!validated.has(track)){schedule(track);validated.add(track)}
        const samples=track.replay??[]
        let cursor=from
        for(const lease of track.ownership){
            if(lease.until<=from+eps)continue
            if(lease.at>=until-eps)break
            if(lease.at>cursor+eps)throw new Error('Gap in source recording on '+side)
            const stop=lease.until>=until-eps?until:lease.until
            if(lease.owner!=='timeline'&&lease.owner!=='unavailable'&&lease.owner!=='replay')
                throw new Error('Source must contain recorded inputs')
            addLease(map(cursor),map(stop),lease.owner)
            if(lease.owner==='replay'){
                let index=firstAfter(samples,cursor)-1
                if(index<0||samples[index]!.at<lease.at-eps)throw new Error('No pose at clip entry on '+side)
                // An override applies to the specified entry, never to another
                // acquisition after an unavailable section inside this clip.
                let armed=entryGrip==='asRecorded'&&cursor===from
                const first=index
                for(;index<samples.length;index++){
                    const pose=samples[index]!
                    if(pose.at>=stop-eps)break
                    const at=map(index===first?cursor:pose.at)
                    if(replay.length&&at-replay[replay.length-1]!.at<=eps)
                        throw new Error('Retimed poses collide on '+side)
                    if(!pose.grip)armed=true
                    const key={...pose,at,grip:armed&&pose.grip}
                    if(key.recordedAt===undefined&&at!==pose.at)key.recordedAt=pose.at
                    replay.push(key)
                    if(replay.length>65536)throw new Error('Too many retimed poses')
                }
            }
            cursor=stop
        }
        if(cursor!==until)throw new Error('Clip outside the recorded interval on '+side)
    }
    if(end<limit-eps)addLease(end,limit,outside)
    return replay.length?{ownership,replay,sampling:'hold'}:{ownership}
}

/** Preserve scene cues, photographic settings and every lane not named in edit.
 * Returns a native sequence using the same IR as individual recordings. */
export function performance(base:Sequence|undefined,edit:Performance){
    if(!edit.left&&!edit.right)throw new Error('Select at least one hand to replace')
    const {left,ownership,replay,sampling,...common}=base??{}
    const right=edit.right?montage('right',edit.right,edit.outside):{ownership,replay,sampling}
    return schedule({...common,...right,left:edit.left?montage('left',edit.left,edit.outside):left})
}
