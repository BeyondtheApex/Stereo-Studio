import {validate} from '../authoring/sdk.js'
import scene from './filigree-focus.js'
import {skinResponse,type SkinProfile} from './styles/skin-response.js'

export function closeUp(profile:SkinProfile={}){
    if(!scene.shading)throw new Error('Missing base material')
    return validate({...scene,shading:skinResponse(scene.shading,profile)})
}
export default closeUp()
