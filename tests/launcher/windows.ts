import type {Project} from 'studio/launcher'
import {asset,validate,withRuntime,type HostWindow} from 'studio'

// Use the GPU window fixture verbatim, except for a fixed simulation clock.
// Registration order deliberately disagrees with the logical target order.
const pair=validate(asset('pair',JSON.parse))
const windows=[
    {target:'auxiliary',title:'Studio second',width:352,height:198,optional:false,input:false,visible:false,vsync:false},
    {target:'desktop',title:'Studio first',width:320,height:180,visible:false,vsync:false}
] as const satisfies readonly HostWindow[]
export default {
    program:withRuntime(pair,{base:{simulation:'fixed',clock:{physicsHz:120,displayHz:120}}}),
    surfaces:{windows},
    launch:{
        device:{validate:true},
        tasks:{workers:2},
        scene:{size:{width:320,height:180},shadow:256},
        playback:{frames:240,loop:false},
        capture:{disabled:true},
        diagnostics:{profile:true,metrics:'frames.csv'}
    }
} satisfies Project
