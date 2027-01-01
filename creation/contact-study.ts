import {studio} from '../authoring/studio.js'
import {keyframes,parallel,scene} from '../authoring/sdk.js'

// Keep the object and the near edge of the counter in frame through the lift.
export default scene({...studio,history:0,motion:parallel(
    keyframes('actor.feet',[{t:0,value:[0,0,-.067]}]),
    keyframes('camera.pivot',[
        {t:0,value:[-.27,1.16,.32]}, {t:.93,value:[-.27,1.16,.32]},
        {t:1.55,value:[-.14,1.32,.3]}, {t:2.2,value:[0,1.3,.30]},
        {t:3.38,value:[.09,1.045,.31]}, {t:4.37,value:[.09,1.045,.31]}
    ]),
    keyframes('camera.yaw',[{t:0,value:1.10},{t:2.4,value:1.05},{t:3.15,value:-.87}]),
    keyframes('camera.pitch',[{t:0,value:.12}]),
    keyframes('camera.distance',[{t:0,value:.71}]),
    keyframes('camera.convergence',[{t:0,value:.71}]),
    keyframes('camera.fov',[{t:0,value:27}]),
    keyframes('style.grain',[{t:0,value:0}])
)})
