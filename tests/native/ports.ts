// This project uses the existing startup workload, in an external directory.
// The consumer is registered first on purpose.
import type {Project} from 'studio/launcher'

export default {
    program:'base.ir.json',
    modules:['aggregate.dll','relay.dll'],
    launch:{
        device:{headless:true,validate:true},
        clock:{startSeconds:0},
        playback:{preset:'live',frames:240},
        tasks:{workers:2},
        scene:{size:{width:320,height:180},shadow:256,interpolatePhysics:true},
        diagnostics:{profile:true,metrics:'frames.csv',views:'views.csv'}
    }
} satisfies Project
