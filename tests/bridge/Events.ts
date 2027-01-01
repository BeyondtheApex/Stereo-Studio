import {Renderer} from '../../authoring/renderer.js'
import {session} from '../../authoring/session.js'
import {screen,invert} from 'studio/shaders'
import camera from '../gpu/renderer/Produce.js'
import scene from '../gpu/renderer/Consume.js'

const g=new Renderer()
const settings={format:'rgba8-unorm',width:7,height:5,semantic:'linear'} as const
const inputColor=g.externalImage('photo',settings)
const positive=g.image('positive',settings)
g.draw({name:'expose',vertex:g.bind(screen,{},{}),fragment:g.bind(invert,{inputColor},{}),
    vertices:3,colors:[{view:positive}]})
const graph=g.plan({pixel:{view:positive,readback:true}})
const links=[{input:'photo',producer:'scene',output:'film',selection:'current'}] as const
const filtered=scene.outputs.find(o=>o.name==='filtered')!
const live={...scene,outputs:[...scene.outputs,{name:'film',view:filtered.view,readback:false}]}

export default session([
    {name:'scene',trigger:'display',graph:live,slots:4,links:[
        {input:'screen',producer:'camera',output:'screen',selection:'latest',initial:'neutral',maxAgeUs:80000}]},
    {name:'camera',trigger:'fixed',frequencyHz:15,graph:camera},
    {name:'meter',trigger:'event',event:'local.a',graph,links},
    {name:'preview',trigger:'event',event:'local.fire',graph,links},
    {name:'capture',trigger:'progressive',event:'local.b',iterations:2,budgetUs:400,graph,links}
])
