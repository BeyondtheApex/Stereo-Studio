import {Renderer} from '../../../authoring/renderer.js'
import {place,screen,solid} from 'studio/shaders'
const g=new Renderer()
const generated=g.buffer('table',48)
const view=g.image('surface',{format:'rgba8-unorm',width:7,height:5,semantic:'linear'})
g.dispatch('place',g.bind(place,{generated},{}),[1,1,1])
g.draw({name:'red',vertex:g.bind(screen,{},{}),fragment:g.bind(solid,{},{}),vertices:3,colors:[{view}]})
export default g.plan({transforms:{view:generated},screen:{view}})
