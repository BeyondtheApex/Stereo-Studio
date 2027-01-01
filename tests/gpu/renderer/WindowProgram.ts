import {Renderer} from '../../../authoring/renderer.js'
import {session} from '../../../authoring/session.js'
import {compose} from '../../../authoring/standard/output.js'
import {project,monitor} from './Screens.js'

const g=new Renderer()
const source=g.externalImage('source',{format:'rgba8-unorm',width:64,height:32,layers:3,semantic:'display'})
const display=g.image('stereo',{format:'rgba8-unorm',width:160,height:96,layers:2,semantic:'display'})
compose(g,{name:'eyes',source,destination:display,order:[1,0]})
const link={input:'source',producer:'camera',output:'image',selection:'current'} as const
export default session([
    {name:'camera',trigger:'display',graph:project(3)},
    {name:'desktop',trigger:'display',graph:monitor(),links:[link]},
    {name:'projection',trigger:'display',graph:g.plan({image:{view:display}}),links:[link]}
])
