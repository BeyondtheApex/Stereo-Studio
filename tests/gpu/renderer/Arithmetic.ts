import {Renderer} from '../../../authoring/renderer.js'
import {narrow} from 'studio/shaders'
const g=new Renderer()
const values=g.buffer('values',16,[1,3,5,7])
const result=g.buffer('result',16)
const dead=g.buffer('unreachable',16)
g.elements('dead',g.bind(narrow,{values,result:dead},{}),4)
g.elements('live',g.bind(narrow,{values,result},{}),4)
export default g.plan({result:{view:result,readback:true}})
