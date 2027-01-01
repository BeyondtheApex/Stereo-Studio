import {scene} from '../sdk.js'
import {rig as source} from '../rig.js'
import {rig as destination} from '../companion.js'
import {retarget} from '../motionlib/retarget.js'
import {settings,acting,camera} from './expressions.js'

export default scene({...settings,motion:camera(1.551),skeleton:retarget(source,destination,acting)})
