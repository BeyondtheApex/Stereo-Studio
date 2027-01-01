import {Renderer} from '../../authoring/renderer.js'
import {session} from '../../authoring/session.js'
import {feedback, poses, surfaceInput} from '../../authoring/solver.js'
import {surfaceProof, liquidProof} from 'studio/shaders'

// These dimensions describe the selected SDK test scene, not the helper.
const pad=13*11, liquid=414
const audit=new Renderer(), preview=new Renderer()
const full=audit.buffer('proof',64+16*(pad+liquid))
audit.dispatch('surface',audit.bind(surfaceProof,{
    poses:poses(audit), fluid:surfaceInput(audit,'fluid',liquid), proof:full,
    deformable:surfaceInput(audit,'deformable',pad), feedback:feedback(4).input(audit,'feedback')
},{}),[Math.ceil(Math.max(pad,liquid)/64),1,1])
const part=preview.buffer('proof',32+16*liquid)
preview.dispatch('liquid',preview.bind(liquidProof,{
    poses:poses(preview), fluid:surfaceInput(preview,'fluid',liquid), proof:part
},{}),[Math.ceil(liquid/64),1,1])

export default session([
    {name:'surface',trigger:'display',slots:3,graph:audit.plan({proof:{view:full,readback:true}})},
    {name:'liquid',trigger:'display',slots:3,graph:preview.plan({proof:{view:part,readback:true}})}
])
