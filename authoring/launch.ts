import type {HostLaunch,LaunchEvent} from './generated/wire.js'
import {checkHostLaunch} from './generated/checks.cjs'
import {checkRecord} from './record.js'
export {launchInfo} from './generated/properties.js'

type Source=Readonly<Pick<LaunchEvent,'name'>>&(
    {readonly frames:readonly number[];readonly frequencyHz?:never}|
    {readonly frames?:never;readonly frequencyHz:number})
export type Launch=Readonly<Omit<HostLaunch,'events'>>&{
    readonly events?:{readonly sources:readonly Source[]}
}

/** Project requests are sparse. Their original values remain visible in the
 * receipt even if the operator explicitly overrides a default. */
export function launch<const T extends Launch>(request:T):T {
    checkRecord(checkHostLaunch,request,'launch')
    const verified:HostLaunch=request
    const names=new Set<string>()
    for(const event of verified.events?.sources??[]){
        if(!/^[a-zA-Z0-9_.-]+$/.test(event.name)||names.has(event.name))
            throw Error('Invalid or duplicate launch event '+event.name)
        names.add(event.name)
        if((event.frames!==undefined)===(event.frequencyHz!==undefined))
            throw Error('Expected a single source for '+event.name)
        if(event.frames?.some((frame,i,a)=>i>0&&frame<=a[i-1]!))
            throw Error('Unordered launch event frames for '+event.name)
    }
    return request
}
