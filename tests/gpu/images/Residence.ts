import {Renderer} from '../../../authoring/renderer.js'
import {inspect} from 'studio/shaders'

const g=new Renderer()
const page=g.externalImage('page',{width:128,height:128,mips:8,streamMips:true,
    format:'rgba8-unorm',semantic:'linear'})
const samples=g.buffer('samples',16)
g.dispatch('inspect',g.bind(inspect,{page,point:{},samples},{}),[1,1,1])
export default g.plan({samples:{view:samples,readback:true}})
