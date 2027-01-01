import type {Project} from 'studio/launcher'
import {launch} from 'studio'

export default {
    program:'Mixed.ir.json',
    launch:launch({
        device:{headless:true,api:14,validate:true},
        input:{bindings:'host.bindings.json'},
        clock:{displayHz:90,startSeconds:.0125},
        playback:{frames:4},
        diagnostics:{metrics:'frames.csv',profile:true},
        capture:{readback:'results'}
    })
} satisfies Project
