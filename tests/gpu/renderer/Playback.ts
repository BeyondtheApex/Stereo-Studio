import {Renderer} from '../../../authoring/renderer.js'
import {session} from '../../../authoring/session.js'
import {screen,invert} from 'studio/shaders'
import producer from './Produce.js'
import numbers from './Compute.js'
const g=new Renderer()
const options={format:'rgba8-unorm',width:7,height:5,semantic:'linear'} as const
const inputColor=g.externalImage('source',options)
const output=g.image('filtered',options)
g.draw({name:'invert',vertex:g.bind(screen,{},{}),fragment:g.bind(invert,{inputColor},{}),
    vertices:3,colors:[{view:output}]})
export default session([
    {name:'filter',trigger:'display',graph:g.plan({result:{view:output,readback:true}}),
        links:[{input:'source',producer:'synthesis',output:'screen',selection:'current'}]},
    {name:'synthesis',trigger:'display',graph:producer},
    {name:'statistics',trigger:'fixed',frequencyHz:15,graph:numbers}
])
