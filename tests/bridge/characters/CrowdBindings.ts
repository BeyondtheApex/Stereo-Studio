import {bindings} from '../../../authoring/bindings.js'

export function cast(size:number){
    const actors=Array.from({length:size},(_,index)=>{
        // Distinct root tracks, identical bind geometry. Actors zero and one
        // keep the same tracks, in both the compact and extended casts.
        const t=index*.08
        const locomotion={root:[{t:0,yaw:-.6+t},{t:1,yaw:.75-t}]}
        return index===0?{skeleton:{asset:'studio.glb',locomotion}}:
            {instanceOf:0,skeleton:{locomotion}}
    })
    return bindings({casts:[{unit:'actors',prefix:'cast',duration:1,actors}]})
}
