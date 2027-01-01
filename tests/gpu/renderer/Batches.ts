import {Renderer} from '../../../authoring/renderer.js'
import {triangle,solid} from 'studio/shaders'

const g=new Renderer()
const image=g.image('color',{format:'rgba8-unorm',width:96,height:64,semantic:'linear'})
const vertex=g.bind(triangle,{},{}),fragment=g.bind(solid,{},{})
const indirect=g.externalBuffer('commands',40)
const indices=g.externalBuffer('indices',12)
g.draw({name:'indexed',vertex,fragment,vertices:3,indices,indirect,drawCount:2,colors:[{view:image}]})
export default g.plan({image:{view:image,readback:true}})
