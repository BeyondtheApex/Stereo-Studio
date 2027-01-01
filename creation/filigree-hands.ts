import {validate} from '../authoring/sdk.js'
import focus from './filigree-focus.js'
import {handFinish,type HandFinish} from './styles/hand-finish.js'

export const handControl=validate({...focus,skeleton:{...focus.skeleton,handDetail:'closeup'}})

export function finishHands(profile:HandFinish={}){
    if(!handControl.shading)throw new Error('Missing surface')
    return validate({...handControl,shading:handFinish(handControl.shading,profile)})
}

export default finishHands()
