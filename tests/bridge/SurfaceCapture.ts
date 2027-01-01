import {Renderer} from '../../authoring/renderer.js'
import {session} from '../../authoring/session.js'
import {poses,feedback,surfaceInput} from '../../authoring/solver.js'
import {capture} from 'studio/shaders'

// Both slots see every 120 Hz publication at 240 Hz. A single readback
// thus contains the complete history for an independent replay check.
const graph=new Renderer(), pad=13*11, particles=414, ticks=72
const history=graph.buffer('history',ticks*(64+16*(pad+particles)))
graph.dispatch('save',graph.bind(capture,{
    poses:poses(graph),
    deformable:surfaceInput(graph,'deformable',pad),
    fluid:surfaceInput(graph,'fluid',particles),
    loads:feedback(4).input(graph,'loads'),
    history
},{}),[Math.ceil(Math.max(pad,particles)/64),1,1])
export default session([{name:'capture',trigger:'display',slots:2,
    graph:graph.plan({history:{view:history,readback:true}})}])
