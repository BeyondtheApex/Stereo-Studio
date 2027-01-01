import {validate} from '../../authoring/sdk.js'
import film from '../../creation/tidelight.js'

// Keep light, skinning, timing and contact targets identical.
export default validate({...film,skeleton:{...film.skeleton,handDetail:'closeup'}})
