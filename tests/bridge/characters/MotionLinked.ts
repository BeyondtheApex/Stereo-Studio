import {Renderer} from '../../../authoring/renderer.js'
import {session} from '../../../authoring/session.js'
import mixed from './Mixed.js'
import {produce} from './Motion.js'

const g=new Renderer()
const {matrices,channels}=produce(g)
export default session([
    {name:'motion',trigger:'display',slots:2,graph:g.plan({matrices:{view:matrices},channels:{view:channels}})},
    {name:'actors',trigger:'display',slots:2,graph:mixed.pipelines[0]!.graph,links:[
        {input:'cast.jointWorld',producer:'motion',output:'matrices',selection:'current'},
        {input:'cast.shapeWeights',producer:'motion',output:'channels',selection:'current'}
    ]}
])
