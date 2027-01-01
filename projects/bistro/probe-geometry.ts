import {Renderer} from 'studio/renderer'
import {geometryPasses} from './geometry.js'
const g=new Renderer()
const {base,normal,z,tint,commands}=geometryPasses(g)
const readback=true
export default g.plan({base:{view:base,readback},normal:{view:normal,readback},depth:{view:z,readback},
    glass:{view:tint,readback},commands:{view:commands,readback}})
