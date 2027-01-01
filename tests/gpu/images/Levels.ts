import {Renderer} from '../../../authoring/renderer.js'
import {decodeLevels} from 'studio/shaders'
const g=new Renderer()
const chain=g.externalImage('chain',{width:7,height:5,layers:2,mips:3,format:'bc7-unorm',semantic:'linear'})
const observed=g.buffer('observed',6*16)
g.dispatch('levels',g.bind(decodeLevels,{chain,observed},{}),[3,2,1])
export default g.plan({observed:{view:observed,readback:true}})
