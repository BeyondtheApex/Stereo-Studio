// This fixture runs unchanged outside the source tree.
import type {Project} from 'studio/launcher'
import {runtimeDefaults} from 'studio'
import {defaults,program} from './scene.js'

if(defaults!==runtimeDefaults)throw new Error('Duplicated SDK instance')

export default {
    program,
    modules:['plugins/coordinates.dll','plugins/observer.dll'],
    launch:{
        device:{headless:true,validate:true},
        clock:{displayHz:90,physicsHz:60},
        playback:{preset:'inherit',frames:11},
        scene:{size:{width:768,height:432},shadow:256},
        capture:{disabled:true,sequence:'eyes'},
        diagnostics:{profile:true,metrics:'frame.csv',events:'events.jsonl',views:'views.csv',actors:'actors.csv'}
    }
} satisfies Project
