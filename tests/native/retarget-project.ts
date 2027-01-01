import type {Project} from 'studio/launcher'

export default {
    program:'track.ir.json',
    modules:['joints.dll'],
    launch:{
        device:{headless:true,validate:true},
        tasks:{workers:2},
        clock:{displayHz:90,physicsHz:120},
        playback:{frames:15},
        scene:{size:{width:768,height:432},shadow:256},
        capture:{disabled:true,sequence:'layers'},
        diagnostics:{metrics:'frames.csv'}
    }
} satisfies Project
