import type {Project} from 'studio/launcher'
import {launch} from 'studio'

export default {
    program:'SurfacePlayer.ir.json',
    launch:launch({
        device:{headless:true,validate:true},
        input:{bindings:'dynamics.bindings.json'},
        clock:{displayHz:240},
        playback:{frames:8},
        diagnostics:{metrics:'frames.csv',profile:true},
        capture:{readback:'results'}
    })
} satisfies Project
