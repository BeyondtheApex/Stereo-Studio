import {Renderer} from '../../../authoring/renderer.js'
import {scene,forward,type Projection} from '../../../authoring/standard/index.js'
import {unlit} from '../../../authoring/standard/templates.js'
import {characters} from '../../../authoring/standard/character.js'
import {layout as studio} from './Studio.js'

// A simple unlit surface should only retain the base map. This uses the
// original level-zero fragment family alongside the optional mip variants.
const g=new Renderer()
const {materials,meshes}=characters(g,'cast',studio,{template:()=>unlit})
const objects=scene(g,{name:'single',materials,objects:[{objectId:1,mesh:meshes[0]!}]})
const projection:Projection=[[1,0,0,0],[0,-1,0,.87],[0,0,-.4,.5],[0,0,0,1]]
const {color}=forward(g,objects,{name:'simple',width:160,height:160,
    views:[{projection,position:[0,1,5]}],lighting:{sun:[0,0,1],radiance:[1,1,1]}})
export default g.plan({color:{view:color,readback:true}})
