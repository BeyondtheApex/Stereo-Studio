import {Renderer} from '../../../authoring/renderer.js'
import {triangle,solid} from 'studio/shaders'
const g=new Renderer()
const target=g.image('color',{format:'rgba8-unorm',width:96,height:64,semantic:'linear'})
g.draw({name:'triangle',vertex:g.bind(triangle,{},{}),fragment:g.bind(solid,{},{}),vertices:3,colors:[{view:target}]})
export default g.plan({image:{view:target,readback:true}})
