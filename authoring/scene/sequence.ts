import {checkShutter} from './shutter.js'
import {sensor} from './camera-sensor.js'
import {checkSequenceInput,checkTimeKey} from '../generated/checks.cjs'
import {limits} from '../generated/properties.js'
import {checkRecord,type Input} from '../record.js'
import type {TimeKey,ReplayInput,ChannelInput,FeedbackInput,BodyLoadInput,SupportMode,
    SupportPlanInput,SequenceInput} from '../generated/wire.js'
export type {Owner,Lease,TimeKey,Mark} from '../generated/wire.js'
export type HandSample=ReplayInput
export type InputTrack=Input<ChannelInput>
export type FeedbackTrigger=Extract<FeedbackInput['on'],'touch'|'grab'|'release'|'step'|'recover'>
export type Pulse=Omit<FeedbackInput,'on'|'marker'>&(
    {on:FeedbackTrigger;marker?:never}|{on:'marker';marker:string})
export type Load=BodyLoadInput&(
    {impulse:NonNullable<BodyLoadInput['impulse']>;duration?:never;force?:never;torque?:never;carriedMass?:never} |
    {duration:number;impulse?:never})
export type Support=Omit<Input<SupportPlanInput>,'reaction'|'loads'>&{
    reaction?:SupportMode|{readonly drives:readonly [string,...string[]]}
    loads?:readonly Load[]
}
/** The transport advances independently of holds and reversals of animation. */
export type Sequence=Omit<Input<SequenceInput>,'version'|'pulses'|'support'|'inputTake'>&{
    inputTake?:SequenceInput['inputTake']
    pulses?:readonly Pulse[]
    support?:Support
}
function sorted<T extends {at:number}>(items:readonly T[],kind:string,strict=true){
    let end=-1
    for(const k of items){
        if(strict?k.at<=end:k.at<end)throw new Error(kind+' must be ordered by transport time')
        end=k.at
    }
}
function checkTrack({replay,ownership}:InputTrack,left=false){
    if(ownership){
        sorted(ownership,'ownership')
        let end=0
        for(const k of ownership){
            if(left&&k.owner==='desktop')throw new Error('Left desktop target requires an explicit recording')
            if(k.at<end||k.until<=k.at)throw new Error('Overlapping or empty ownership lease')
            if(k.owner==='replay'&&!replay?.length)throw new Error('Missing input recording')
            end=k.until
        }
    }
    if(replay){
        sorted(replay,'input')
        for(const k of replay){
            if(k.cancelled&&k.grip)throw new Error('Invalid grip or cancellation')
            if(k.rotation&&Math.abs(Math.hypot(...k.rotation)-1)>=.001)throw new Error('Invalid input rotation')
        }
    }
}
export function checkTimeMap(time:readonly TimeKey[],actor?:{scene:number;local:number}) {
    const lo=actor?limits.minActorTime:limits.minSceneTime
    const hi=actor?limits.maxActorTime:limits.maxSceneTime
    if(!Array.isArray(time)||time.length<lo||time.length>hi)
        throw new Error('Expected '+lo+'..'+hi+' time keys')
    let last=-1
    for(const [i,key] of time.entries()){
        checkRecord(checkTimeKey,key,'time/'+i)
        if((i===0&&key.at!==0)||key.at<=last||(actor&&key.at>actor.scene))
            throw new Error('time/'+i+'/at must start at zero and increase within its owner')
        if(actor&&key.animation>actor.local)throw new Error('time/'+i+'/animation exceeds actor duration')
        last=key.at
    }
}
export function schedule<const S extends Sequence>(spec:S){
    // Keep the exact author type in the result, including tuple lengths
    // and the narrower relation between feedback events and markers.
    const input:unknown=spec
    checkRecord(checkSequenceInput,input,'sequence')
    const {time,markers,support}=spec
    if(spec.inputTake!==undefined){
        const take=spec.inputTake
        if(take.ticks/take.rate>3600)throw new Error('Input take too long')
        for(const [i,poll] of take.observations.entries()){
            const last=take.observations[i-1]
            if(poll.tick>take.ticks||poll.at>poll.tick/take.rate+1e-9||
               (last?(!poll.tick||poll.tick<last.tick||poll.at+1e-9<last.at):(poll.tick!==0||poll.at!==0)))
                throw new Error('Invalid input take order at '+i)
            if((poll.lease===undefined)!==(poll.validUntil===undefined)||
               (poll.lease!==undefined&&(!poll.lease||(poll.validUntil??0)<=poll.at||!poll.right?.targeted)))
                throw new Error('Invalid input lease at '+i)
            for(const [name,x] of Object.entries({desktop:poll.desktop,right:poll.right,left:poll.left})){
                if(!x)continue
                const provider=name==='desktop'?x.owner==='desktop'||x.owner==='timeline':
                    x.owner==='controller'||x.owner==='unavailable'
                if(!provider||x.at>poll.at+1e-9||(x.pressed&&x.cancelled&&!(name==='right'&&poll.controllerRelease))||
                   (x.rotation&&Math.abs(x.rotation.reduce((s,v)=>s+v*v,0)-1)>=.001))
                    throw new Error('Invalid input '+name+' at '+i)
            }
        }
    }
    if(spec.shutter!==undefined)checkShutter(spec.shutter)
    if(time!==undefined)checkTimeMap(time)
    if(markers!==undefined){
        const unique=new Set<string>()
        let last=-1
        for(const [i,k] of markers.entries()){
            if(k.at<last)throw new Error('markers/'+i+'/at must follow transport order')
            if(unique.has(k.name))throw new Error('Marker names must be unique')
            unique.add(k.name)
            last=k.at
        }
    }
    checkTrack(spec)
    if(spec.left)checkTrack(spec.left,true)
    for(const c of spec.pulses??[]){
        if(c.on==='marker'){
            if(!markers?.some(m=>m.name===c.marker))throw new Error('Unknown feedback marker')
        }else if(c.marker!==undefined||!['grab','release','touch','step','recover'].includes(c.on))
            throw new Error('Invalid feedback trigger')
    }
    if(support){
        const mode=support.reaction??'contact'
        if(typeof mode==='object'&&new Set(mode.drives).size!==mode.drives.length)
            throw new Error('Expected unique support drives')
        if(mode!=='contact'&&support.holdMass)throw new Error('Measured reaction already includes payload')
        if(support.loads){
            sorted(support.loads,'external loads',false)
            for(const l of support.loads){
                if(l.impulse){
                    if(l.duration!==undefined||l.force||l.torque||l.carriedMass!==undefined)
                        throw new Error('An impulse must be instantaneous')
                }else if(!l.duration||(!l.force&&!l.torque&&l.carriedMass===undefined))
                    throw new Error('Missing external load')
            }
        }
        if(support.seat&&support.seat.until<=support.seat.at)throw new Error('Invalid seated interval')
    }
    return {...spec,version:1 as const,...(spec.sensor?{sensor:sensor(spec.sensor)}:{})}
}
