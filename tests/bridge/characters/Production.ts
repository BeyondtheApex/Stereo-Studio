import {Renderer} from '../../../authoring/renderer.js'
import {session,type Pipeline} from '../../../authoring/session.js'
import {poses,transformBytes} from '../../../authoring/solver.js'
import {forward,guides,type Projection,type Camera,type Buffer,type Supply} from '../../../authoring/standard/index.js'
import {compose} from '../../../authoring/standard/output.js'
import {placeActors} from './Placed.js'
import {key,points} from './Light.js'

// Shared geometry, materials, skin dispatch and solver placement for a
// two-layer tracking camera and an independent, fixed desktop observer.
const g=new Renderer()
const {prepared}=placeActors(g,-2.6,graph=>{
    const stream=poses(graph,1)
    return graph.slice(stream,stream.count-transformBytes,transformBytes)
})
const width=320,height=180
const projection:Projection=[[2/4.8,0,0,0],[0,-1,0,.87],[0,0,-.4,-.54],[0,0,0,1]]
const observer:Camera={projection,position:[0,1,5]}
// Both views sample the same light publication and frame constants.
const lamps=points.input(g)
let frame:Buffer|undefined
const supplyLights:Supply=(name,{words})=>name.endsWith('.points')?lamps:
    (frame??=g.buffer('shared.frame',4*words.length,words))
const rig={width,height,channels:guides,supplyLights,
    lighting:{sun:[.2,.35,1],radiance:[1,1,1],ambient:[.2,.2,.2],points:[key]}} as const
const lens=forward(g,prepared,{...rig,name:'tracked',views:[observer,observer],
    supplyViews:(name,{words})=>g.externalBuffer(name,4*words.length)})
const monitor=forward(g,prepared,{...rig,name:'fixed',views:[observer]})
if(!monitor.id||!lens.id)throw Error('Missing camera IDs')
const graph=g.plan({tracked:{view:lens.color},monitor:{view:monitor.color},instances:{view:prepared.instances,readback:true},
    trackedRaw:{view:lens.color,readback:true},monitorRaw:{view:monitor.color,readback:true},
    stereoIds:{view:lens.id,readback:true},fixedIds:{view:monitor.id,readback:true}})

function output(name:string,from:string,layers:number,x:number,y:number):Pipeline{
    const g=new Renderer()
    const source=g.externalImage('image',{width,height,layers,format:'rgba16-float',semantic:'linear'})
    const destination=g.image('display',{width:x,height:y,layers,format:'rgba8-unorm',semantic:'display'})
    compose(g,{name,source,destination})
    return {name,trigger:'display',graph:g.plan({picture:{view:destination}}),
        links:[{input:'image',producer:'actors',output:from,selection:'current'}]}
}

export default session([{name:'actors',trigger:'display',slots:2,graph},
    output('desktop','monitor',1,width,height),output('projection','tracked',2,160,96)])
