import {scene} from '../../authoring/sdk.js'
import {film,score} from '../../creation/late-train.js'
import {linked} from './cast.js'

export default scene({...film,skeleton:score.skeleton,cast:linked})
