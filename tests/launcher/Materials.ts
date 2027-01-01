import type {Project} from 'studio/launcher'
import {launch} from 'studio'

export default {
    program:'Materials.ir.json',
    launch:launch({
        device:{headless:true,api:14,validate:true},
        clock:{displayHz:90},
        playback:{frames:6},
        diagnostics:{metrics:'frames.csv',profile:true},
        capture:{readback:'results'}
    })
} satisfies Project
