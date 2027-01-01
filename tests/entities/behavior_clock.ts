import {behaviors,restoreProperty,scene,setProperty,when} from '../../authoring/sdk.js'
import {studio} from '../../authoring/studio.js'

// At 15 Hz these cues fall within one display interval, but one fixed input
// sample separates them. At 240 Hz the presentation also sees the pulse.
export default scene({
    ...studio,
    sequence:{markers:[{at:.004,name:'begin'},{at:.012,name:'end'}]},
    behaviors:behaviors(
        when({event:'marker',marker:'begin'},setProperty('actor.grip',true)),
        when({event:'marker',marker:'end'},restoreProperty('actor.grip'))
    )
})
