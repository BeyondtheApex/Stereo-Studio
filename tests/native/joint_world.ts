// Exercise all producer paths in one scene. Use the existing two-actor,
// GPU-driven rigid geometry and independent multiview fixtures together.
import joints from './retarget.js'
import rigid from '../compute/physical.js'
import views from '../gpu/Views.js'
import {samplePhysics,scene,validateCompute,withPresentation} from '../../authoring/sdk.js'

const physical=rigid.compute!
const animation=joints.compute
const compute=animation?validateCompute({...physical,
    buffers:[...physical.buffers,...animation.buffers],
    steps:[...physical.steps,...animation.steps],
    palette:animation.palette
}):physical

// Consume the same joint transform and geometry in the stereo and mono
// pipelines. The direct control keeps every physical draw and every view.
const {views:implicit,...program}=joints
export default withPresentation(scene({...program,world:rigid.world,outputs:views.outputs,compute}),
    {transform:samplePhysics()})
