import live from './controller-object.js'
import {asset,bindRecording,recording,scene} from '../../authoring/sdk.js'
const take=asset('hands',s=>recording(s,{until:8}))
export default scene({...live,sequence:bindRecording(live.sequence,take)})
