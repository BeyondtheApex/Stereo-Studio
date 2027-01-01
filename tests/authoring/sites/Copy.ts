import {Renderer} from '../../../authoring/renderer.js'
import {record} from './Transfer.js'

const graph=new Renderer()
const view=record(graph)
export default graph.plan({color:{view}})
