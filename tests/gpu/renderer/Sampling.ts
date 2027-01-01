import {Renderer} from '../../../authoring/renderer.js'
import {screen,halfDepth,probe,writeDepth} from 'studio/shaders'
const g=new Renderer()
const palette=g.image('palette',{format:'rgba8-unorm',semantic:'linear',width:2,height:1,initial:[0xff0000ff,0xff00ff00]})
const depthMap=g.image('depth',{format:'depth32-float',semantic:'depth',width:4,height:4})
const view=g.image('target',{format:'rgba32-float',semantic:'linear',width:4,height:4})
const vertex=g.bind(screen,{},{})
g.draw({name:'depthOnly',vertices:3,vertex:g.bind(halfDepth,{},{}),fragment:g.bind(writeDepth,{},{}),colors:[],
    depth:{view:depthMap,bias:{constant:256,slope:1.35}}})
const fragment=g.bind(probe,{palette,depthMap,linearClamp:'linear-clamp',wrapped:'trilinear-repeat',
    compareDepth:'linear-less-equal'},{})
g.draw({name:'sample',vertices:3,vertex,fragment,colors:[{view}]})
export default g.plan({image:{view,readback:true},depth:{view:depthMap,readback:true}})
