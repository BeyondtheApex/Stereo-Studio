import {Renderer} from '../../authoring/renderer.js'
import {session} from '../../authoring/session.js'
import {poses,feedback,surfaceInput} from '../../authoring/solver.js'
import {reactionProof,liquidProof} from 'studio/shaders'

// One publication, two independent consumers. Only the first reads the ECS.
const pad=13*11, liquid=414
const a=new Renderer(), b=new Renderer()
const impact=a.buffer('forces',32+16*pad)
a.dispatch('impact',a.bind(reactionProof,{
    deformable:surfaceInput(a,'deformable',pad),
    feedback:feedback(4).input(a,'loads'),
    proof:impact
},{}),[Math.ceil(pad/64),1,1])
const visible=b.buffer('visible',32+16*liquid)
b.dispatch('spill',b.bind(liquidProof,{
    poses:poses(b),fluid:surfaceInput(b,'fluid',liquid),proof:visible
},{}),[Math.ceil(liquid/64),1,1])
export default session([
    {name:'impact',trigger:'display',graph:a.plan({forces:{view:impact,readback:true}})},
    {name:'spill',trigger:'display',graph:b.plan({visible:{view:visible,readback:true}})}
])
