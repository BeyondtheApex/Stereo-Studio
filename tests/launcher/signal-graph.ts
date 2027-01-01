import {Renderer} from '../../authoring/renderer.js'
import {session} from '../../authoring/session.js'
import {screen,solid} from 'studio/shaders'

// Only event-driven work. Idle pulses still need visible timing records.
const graph=new Renderer()
const color=graph.image('surface',{format:'rgba8-unorm',width:7,height:5,semantic:'linear'})
graph.draw({name:'red',vertex:graph.bind(screen,{},{}),fragment:graph.bind(solid,{},{}),
    vertices:3,colors:[{view:color}]})
const image=graph.plan({result:{view:color,readback:true}})
const exposure={trigger:'progressive',event:'shutter',iterations:2,budgetUs:100,finalReadback:true,graph:image} as const
export default session([
    {name:'meter',trigger:'event',event:'meter',graph:image},
    {name:'left',...exposure},
    {name:'right',...exposure},
])
