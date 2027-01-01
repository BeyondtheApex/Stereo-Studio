import {scene} from '../sdk.js'
import {rig as source} from '../rig.js'
import {rig as destination} from '../companion.js'
import {retarget} from '../motionlib/retarget.js'
import {choreography} from '../motionlib/index.js'
import {performance,score,actions} from './locomotion.js'

const body=retarget(source,destination,score.skeleton)
const {locomotion}=choreography(destination,actions).skeleton
export default scene({...performance,skeleton:{...body,locomotion}})
