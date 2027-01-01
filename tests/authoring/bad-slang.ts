import {scene,shading,bind} from '../../authoring/sdk.js'
import {showHands} from './programs.js'
import {film,score} from '../../creation/late-train.js'
// Exercise compiler failure after a module edit, without changing its TS signature.
const broken={...showHands,source:'studio:tests/authoring/bad-slang.slang'}
const invalid=shading({},()=>({surface:bind(broken,{})}))
export default scene({...film,skeleton:score.skeleton,shading:invalid})
