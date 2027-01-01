import type {Project} from 'studio/launcher'

export default {
    program:'base.ir.json',
    solver:'none',
    launch:{
        device:{headless:true,validate:true},
        clock:{displayHz:90,physicsHz:120},
        playback:{frames:4,loop:false},
        scene:{avatar:'models/lead.glb',shaders:'library',size:{width:480,height:270},shadow:256},
        capture:{disabled:true,sequence:'eyes'},
        diagnostics:{metrics:'frame.csv',views:'views.csv',actors:'actors.csv'}
    }
} satisfies Project
