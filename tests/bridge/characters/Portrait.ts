import type {Renderer} from '../../../authoring/renderer.js'
import {session} from '../../../authoring/session.js'
import {forward,guides,type Projection} from '../../../authoring/standard/index.js'
import type {placeActors} from './Placed.js'

export function portrait(g:Renderer,{vertices,prepared}:ReturnType<typeof placeActors>){
    const width=480,height=200
    const project=(x:number,shear=0):Projection=>[[2/4.8,0,shear,x],[0,-1,0,.87],[0,0,-.4,.5],[0,0,0,1]]
    const views=[-.02,.02].map(x=>({projection:project(x),position:[-x,1,5] as const}))
    const {depth,color,id,normal,shadow}=forward(g,prepared,{name:'eye',width,height,views,
        channels:guides,prepass:true,lighting:{sun:[.2,.35,1],radiance:[1,1,1],ambient:[.2,.2,.2],
            points:[{at:[0,1.5,1.5],radius:.3,color:[1,.85,.75],intensity:1}],
            shadow:{projection:project(0,.2),width,height}}})
    if(!id||!normal||!shadow)throw Error('Missing guide buffers')
    const graph=g.plan({
        vertices:{view:vertices,readback:true},instances:{view:prepared.instances,readback:true},
        id:{view:id,readback:true},color:{view:color,readback:true},depth:{view:depth,readback:true},
        normal:{view:normal,readback:true},shadow:{view:shadow,readback:true}
    })
    return session([{name:'actors',trigger:'display',slots:2,graph}])
}
