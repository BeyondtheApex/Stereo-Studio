import {Renderer} from '../../../authoring/renderer.js'
import {apply} from 'studio/shaders'
const g=new Renderer()
const values=g.buffer('arguments',76,Array.from({length:19},(_,i)=>i))
const result=g.buffer('numbers',76)
if(false){
    // @ts-expect-error Both reflected constants are required.
    g.bind(apply,{values,result},{scale:3})
}
const kernel=g.bind(apply,{values,result},{scale:3,bias:7})
g.elements('transform',kernel,19)
export default g.plan({numbers:{view:result,readback:true}})
