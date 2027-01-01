import {Renderer} from '../../authoring/renderer.js'
import {apply} from 'studio/shaders'
import {transforms} from './schema.js'

const g=new Renderer()
const length=g.externalBuffer('length',4)
const count=g.buffer('count',4)
const out=g.buffer('out',transforms.stride*transforms.capacity)
g.copy('rows',transforms.input(g),out)
g.elements('unpack',g.bind(apply,{values:length,result:count},{scale:1,bias:0}),1)
export default g.plan({rows:{view:out,readback:true},count:{view:count,readback:true}})
