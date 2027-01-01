import {Renderer} from '../../../authoring/renderer.js'
import {filter,forward,guides,scene} from '../../../authoring/standard/index.js'
import {fullscreen,outline} from 'studio/shaders'
import {flat,lit,width,height,pose,views,quad} from './layout.js'

// Declare the second scratch first. Independent names and lifetime order
// must not depend on declaration order or on a physical allocation number.
const g=new Renderer()
const data=g.buffer('seed',32,[1,3,5,7,2,4,6,8])
const b=g.buffer('b',16),a=g.buffer('a',16)
const odd=g.buffer('odd',16),even=g.buffer('even',16)
g.copy('loadA',g.slice(data,0,16),a)
g.copy('readA',a,odd)
g.copy('loadB',g.slice(data,16,16),b)
g.copy('readB',b,even)

const mesh=quad(g)
function frame(name:string,offset:number){
    const display=scene(g,{name,materials:[
        {template:flat,base:[.875,.125,.125,1]},
        {template:lit,base:[.025,.9,.025,1],roughness:.68}
    ],objects:[
        {mesh,objectId:3,current:pose(4+offset,6,32,26,.25)},
        {mesh,objectId:4,current:pose(24,6+offset,50,32,.5),palette:{0:1}}
    ]})
    const target=forward(g,display,{name:name+'.eye',views,width,height,channels:guides,prepass:true,
        lighting:{sun:[0,0,-1],radiance:[1,1,1],ambient:[.05,.05,.05]}})
    const {color,normal:n,depth}=target
    if(!n)throw Error('Expected normals')
    const vertex=g.bind(fullscreen,{},{}),fragment=g.bind(outline,{image:color,normals:n,depth},{weight:.75})
    return filter(g,name+'.outline',target,{vertex,fragment})
}
const first=frame('front',0),second=frame('follow',7)
export default g.plan({odd:{view:odd,readback:true},even:{view:even,readback:true},
    first:{view:first,readback:true},second:{view:second,readback:true}})
