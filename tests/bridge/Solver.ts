import {Renderer} from '../../authoring/renderer.js'
import {session} from '../../authoring/session.js'
import {feedback,poses} from '../../authoring/solver.js'
import {inspect,poseOnly} from 'studio/shaders'

const audit=new Renderer()
const full=audit.buffer('proof',64)
audit.dispatch('inspect',audit.bind(inspect,{poses:poses(audit),feedback:feedback(4).input(audit,'feedback'),proof:full},{}),[1,1,1])
const preview=new Renderer()
const short=preview.buffer('proof',32)
preview.dispatch('poseOnly',preview.bind(poseOnly,{poses:poses(preview),proof:short},{}),[1,1,1])
export default session([
    {name:'audit',trigger:'display',slots:3,graph:audit.plan({proof:{view:full,readback:true}})},
    {name:'preview',trigger:'display',slots:3,graph:preview.plan({proof:{view:short,readback:true}})}
])
