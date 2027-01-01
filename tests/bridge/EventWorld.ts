import world from './World.js'
import {runtime} from '../../authoring/runtime.js'
export default runtime({...world,modules:['events'],events:['local.a','local.fire','local.b']})
