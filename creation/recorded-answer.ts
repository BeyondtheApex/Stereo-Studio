import answer from './answer.js'
import {asset,bindRecording,recording,scene} from '../authoring/sdk.js'

// Supply the file produced by --input-log using --asset hands=filename.jsonl.
const take=asset('hands',text=>recording(text))
export default scene({...answer,sequence:bindRecording(answer.sequence,take)})
