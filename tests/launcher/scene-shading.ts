import {bind,shading,validate} from '../../authoring/sdk.js'
import program from '../runtime/VisualStartup.js'
import {showHands} from '../authoring/programs.js'

// The user-selected built-in library must coexist with this scene's material.
export default validate({...program,shading:shading({},()=>({surface:bind(showHands,{})}))})
