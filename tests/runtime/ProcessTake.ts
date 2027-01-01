// The existing startup fixture, with the same rules for a live device and
// a recording of what the fixed writer actually consumed.
import base from './startup.js'
import {studio} from '../../authoring/studio.js'
import {behaviors,restoreProperty,scene,setProperty,when,asset,bindRecording,recording} from '../../authoring/sdk.js'

const track=asset('take',text=>text.trim()?recording(text):undefined)
const cues={markers:[{at:.17,name:'start'},{at:.44,name:'end'}]}
export default scene({...studio,runtime:base.runtime,
    sequence:track?bindRecording(cues,track):cues,
    behaviors:behaviors(
        when({event:'ownership',left:false,owner:'controller'},setProperty('camera.yaw',.32)),
        when({event:'ownership',left:false,owner:'timeline'},restoreProperty('camera.yaw')),
        when({event:'marker',marker:'start'},setProperty('light.power',2.7)),
        when({event:'marker',marker:'end'},restoreProperty('light.power'))
    )
})
