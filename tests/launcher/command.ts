import type {Project} from 'studio/launcher'

// The operator can clear this input to record, or select another file when
// preparing the project. Output names stay relative to the launch receipt.
export default {
    program:'base.ir.json',
    solver:'none',
    launch:{
        device:{headless:true,validate:true},
        clock:{displayHz:90,physicsHz:120},
        playback:{frames:8,loop:false},
        scene:{size:{width:480,height:270},shadow:256},
        capture:{disabled:true,sequence:'eyes'},
        input:{commandReplay:'commands.json'},
        diagnostics:{metrics:'frame.csv',views:'views.csv',actors:'actors.csv',events:'events.jsonl'}
    }
} satisfies Project
