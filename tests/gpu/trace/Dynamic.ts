import {Renderer} from '../../../authoring/renderer.js'
import {deform,inspect} from 'studio/shaders'

const g=new Renderer()
const depth=g.externalBuffer('depth',4)
const positions=g.buffer('positions',48)
g.dispatch('deform',g.bind(deform,{depth,positions},{}),[1,1,1])
const scene=g.acceleration('scene',[{positions,vertices:3,stride:16}],{mode:'update',instances:[
    {id:17,mask:1},{id:91,mask:2,transform:[1,0,0,4,0,1,0,0,0,0,1,0]}]})
const hits=g.buffer('hits',64)
g.dispatch('inline',g.bind(inspect,{scene,hits},{}),[1,1,1])
export default g.plan({query:{view:hits,readback:true}})
