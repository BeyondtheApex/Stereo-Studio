// External SDK project using the same native command ports as the ordinary take.
import {launch} from 'studio'
import type {Project} from 'studio/launcher'
import base from './ports.js'

export default {
    ...base,
    launch:launch({
        ...base.launch,
        events:{sources:[{name:'flash',frames:[3,111,203,275,391,475]},
                         {name:'meter',frequencyHz:15}]},
        capture:{folder:'shots',photoEvery:10000}
    })
} satisfies Project
