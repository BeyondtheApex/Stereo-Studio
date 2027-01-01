import {keyframes,parallel,scene} from '../../authoring/sdk.js'
import {rig} from '../../authoring/rig.js'
import handover from './handover.js'

// Keep the existing controller and aperture sequence intact. The same clock
// crosses the half-open hard switch, reverses a source clip across a loop,
// blends a masked gesture and evaluates each scalar easing curve.
export default scene({...handover,
    motion:parallel({duration:handover.duration,tracks:handover.tracks??[]},
        keyframes('actor.yaw',[
            {t:0,value:0,ease:'inQuad'},{t:.25,value:.02,ease:'linear'},
            {t:.5,value:-.01,ease:'step'},{t:.75,value:.03,ease:'smooth'},
            {t:1,value:.01,ease:'outQuad'},{t:1.5,value:-.015,ease:'inOutCubic'},
            {t:2,value:0}
        ])),
    skeleton:{...handover.skeleton,
        sources:[{id:'gestures',asset:'assets/characters/gestures.gltf',translation:'all',scale:rig.height/1.72}],
        clips:[
            ...handover.skeleton!.clips!,
            {source:'gestures',clip:'advance',start:0,end:2,rootMotion:'extract',
                speed:-1.5,weight:.003,offset:.125},
            {source:'gestures',clip:'wave',start:.25,end:1.75,speed:-1.25,offset:.5,
                weight:.35,mode:'additive',mask:['RightArm'],fadeIn:.25,fadeOut:.375}
        ]}
})
