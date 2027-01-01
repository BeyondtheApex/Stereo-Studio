import type {Project} from 'studio/launcher'
import {launch} from 'studio'

const shutter={name:'shutter',frames:[1,7]} as const
export default {
    program:'graph.ir.json',
    launch:launch({
        device:{headless:true,api:14,validate:true},
        playback:{frames:13}, clock:{displayHz:90,startSeconds:1.25},
        tasks:{budgetUs:100},
        events:{sources:[{name:'meter',frequencyHz:15},shutter]},
        diagnostics:{metrics:'signals.csv',profile:true},
        capture:{readback:'results'}
    })
} satisfies Project

// Compile-time shape checks use no additional startup work.
if(false){
    // @ts-expect-error each source owns exactly one clock
    launch({events:{sources:[{name:'photo',frequencyHz:15,frames:[0]}]}})
    // @ts-expect-error the public device request accepts numeric API versions
    launch({device:{api:'14'}})
    // @ts-expect-error the public scene request admits only supported samples
    launch({scene:{samples:3}})
    // @ts-expect-error flags are not project properties
    const raw:Project={program:'graph.ir.json',options:{'--headless':true}}
    void raw
}
