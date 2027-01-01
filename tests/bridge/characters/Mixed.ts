import {Renderer} from '../../../authoring/renderer.js'
import {portrait} from './Portrait.js'
import {contracts} from './contracts.js'
import {placeActors} from './Placed.js'

contracts()
const g=new Renderer()
export default portrait(g,placeActors(g))
