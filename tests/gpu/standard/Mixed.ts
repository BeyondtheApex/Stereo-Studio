import {Renderer} from '../../../authoring/renderer.js'
import {scene,forward,filter,guides,rgba8,type Material,type ObjectInstance} from '../../../authoring/standard/index.js'
import {fullscreen,outline,temporal} from 'studio/shaders'
import {flat,lit,poster,shifted,width,height,project,pose,views,quad} from './layout.js'

const g=new Renderer()
const mesh=quad(g)
const mask=rgba8(g,'twoCells',2,1,[0x00ffffff,0xffffffff],'linear')
const grey=rgba8(g,'paint',1,1,[0xff808080],'srgb')
const normal=rgba8(g,'detail',1,1,[0xffff80bf],'data')
const materials:Material[]=[
    {template:flat,base:[.875,.125,.125,1]},
    {template:lit,base:[.025,.9,.025,1],roughness:.68},
    {template:poster,base:[.015,.05,.9,1],custom:[.6,0,0,0]},
    {template:flat,mode:'clip',base:[1,1,0,1],baseMap:mask,cutoff:.5},
    {template:flat,mode:'alpha',base:[0,1,0,.5]},
    {template:flat,mode:'alpha',base:[0,0,1,.5]},
    {template:flat,baseMap:grey,normalMap:normal,emission:[.03125,0,0]},
    {template:shifted,base:[.25,.5,.75,1]}
]
const object=(objectId:number,material:number,x:number,y:number,w=12,z=.5):ObjectInstance=>
    ({objectId,mesh,current:pose(x,y,w,10,z),palette:{0:material}})
const prepared=scene(g,{name:'display',materials,objects:[
    {...object(11,0,4,4),previous:pose(2,4,12,10)},
    object(12,1,20,4),object(13,2,36,4),{...object(14,0,52,4),tint:[.5,1,1,1]},
    object(15,3,4,18,16,.25),object(16,0,24,18,16,.75),
    // Intentionally give the closer layer first.
    {...object(18,5,24,18,16,.25),distance:2},
    {...object(17,4,24,18,16,.5),distance:5},
    object(19,6,44,18),
    object(20,1,4,32,32,.75),object(21,0,0,32,8,.25),
    {objectId:22,mesh:quad(g,'split',true),current:pose(40,32,24,10),palette:{1:2}},
    object(23,7,60,18,8,.25)
]})
const target=forward(g,prepared,{name:'eye',width,height,views,channels:guides,prepass:true,
    lighting:{sun:[0,0,-1],radiance:[1,1,1],ambient:[.05,.05,.05],
        points:[{at:[28,5,-4],radius:.5,color:[.2,.4,.1],intensity:2}],
        shadow:{projection:project(0,-16),width,height}}})
const {depth,color,normal:n,material,motion,id,shadow}=target
if(!n||!material||!motion||!id||!shadow)throw Error('Missing requested attachment')
const vertex=g.bind(fullscreen,{},{})
const ink=filter(g,'edge',target,{vertex,fragment:g.bind(outline,{image:color,normals:n,depth},{weight:.75})})
const previous=g.image('history',{width,height,layers:2,format:'rgba8-unorm',semantic:'linear',
    initial:Array.from({length:2*width*height},(_,p)=>p%4<2?0xff000000:0xff0000ff)})
const resolved=filter(g,'resolve',target,{vertex,fragment:g.bind(temporal,{image:color,motion,previous},{weight:.25})})
export default g.plan({
    color:{view:color,readback:true},normal:{view:n,readback:true},material:{view:material,readback:true},
    motion:{view:motion,readback:true},id:{view:id,readback:true},depth:{view:depth,readback:true},
    shadow:{view:shadow,readback:true},outline:{view:ink,readback:true},temporal:{view:resolved,readback:true}
})
