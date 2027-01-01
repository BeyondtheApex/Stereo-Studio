import {Renderer} from '../../../authoring/renderer.js'
import {forward,scene,texture,type Lighting} from '../../../authoring/standard/index.js'
import {deform} from 'studio/shaders'
import {flat,lit,poster,width,height,views,pose,quad} from './layout.js'
import {contracts} from './contracts.js'

contracts()
const g=new Renderer()
const initial=quad(g)
const deformed=g.buffer('deformed',initial.vertices.count)
g.elements('deform',g.bind(deform,{geometry:initial.vertices,deformed},{}),4)
const mesh={...initial,vertices:deformed,previous:initial.vertices}
const paint=texture(g.externalImage('paint',{format:'rgba8-unorm',semantic:'linear',width:1,height:1}),'linear')
const display=scene(g,{name:'display',materials:[{template:flat,baseMap:paint},{template:lit}],
    supplyMaterials:(name,table)=>g.externalBuffer(name,table.words.length*4),objects:[
        {mesh,objectId:3,current:pose(4,6,12,10)},
        {mesh,objectId:4,current:pose(24,6,12,10),palette:{0:1}}
    ]})
const lighting:Lighting={sun:[0,0,-1],radiance:[1,1,1]}
const frame={width,height,views:views.slice(0,1),lighting}
const {color,id}=forward(g,display,{...frame,name:'selected',channels:['id']})
if(!id)throw Error('Missing identity attachment')
const comparison=scene(g,{name:'comparison',materials:[
    {template:lit,base:[.025,.9,.025,1],roughness:.68},
    {template:poster,base:[0,0,1,1],custom:[.6,0,0,0]}
],objects:[
    {mesh,objectId:5,current:pose(4,6,12,10)},
    {mesh,objectId:6,current:pose(24,6,12,10),palette:{0:1}}
]})
const other=forward(g,comparison,{...frame,name:'plain'})
if(other.id||other.motion||other.normal||other.material||other.shadow)throw Error('Unexpected auxiliary output')
export default g.plan({color:{view:color,readback:true},id:{view:id,readback:true},
    comparison:{view:other.color,readback:true}})
