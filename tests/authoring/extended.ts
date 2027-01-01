import {keyframes,overrideTracks,validate} from '../../authoring/sdk.js'
import orrery from '../../creation/orrery.js'

// Same unreachable point in both takes. Preserve the physical hand, pressure,
// camera, world and rig. Only switch the amount of upper-body assistance.
export function extended(weight:number){
    const cast=orrery.cast!
    const direction=cast.direction!
    const reaches=direction.reaches!.map(r=>({...r,target:{body:'$prop',offset:[.132,-.014,-.073] as const}}))
    const motion=overrideTracks({duration:orrery.duration,tracks:orrery.tracks!},
        keyframes('actor.reachAssist',[{t:0,value:0},{t:3.03,value:0},{t:3.65,value:weight},
            {t:5.41,value:weight},{t:6.12,value:0}]))
    return validate({...orrery,cast:{...cast,direction:{...direction,reaches}},tracks:[...motion.tracks]})
}
export default extended(1)
