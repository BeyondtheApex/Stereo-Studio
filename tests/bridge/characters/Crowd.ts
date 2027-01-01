import {Renderer} from '../../../authoring/renderer.js'
import {session} from '../../../authoring/session.js'
import {scene,forward,type Projection,type Affine} from '../../../authoring/standard/index.js'
import {characters,type CharacterLayout} from '../../../authoring/standard/character.js'
import {unlit} from '../../../authoring/standard/mipped.js'

/** The layout comes from an actual cold import of one asset with N actors.
 * Each view draws the same pose buffer. The first two actors stay in their
 * cells when the remaining fourteen join or leave the cast. */
export function crowd(layout:CharacterLayout){
    const graph=new Renderer()
    const {vertices,meshes,materials}=characters(graph,'cast',layout,{template:()=>unlit})
    const place=(i:number):Affine=>[
        [1,0,0,1.25*(i%4-1.5)],
        [0,1,0,2*Math.floor(i/4)],
        [0,0,1,0]
    ]
    const prepared=scene(graph,{name:'crowd',materials,
        objects:meshes.map((mesh,i)=>({mesh,objectId:i+1,current:place(i)}))})
    const project=(x:number):Projection=>[[2/5,0,0,x],[0,-.25,0,.975],[0,0,-.4,.5],[0,0,0,1]]
    const views=[-.015,.015].map(x=>({projection:project(x),position:[-x,4,5] as const}))
    const {id,color}=forward(graph,prepared,{name:'stereo',width:320,height:480,views,
        channels:['id'],lighting:{sun:[.2,.35,1],radiance:[1,1,1],ambient:[.2,.2,.2]}})
    if(!id)throw Error('Missing actor IDs')
    let offset=0
    const samples=Object.fromEntries(layout.actors.map((actor,index)=>{
        const view=graph.slice(vertices,offset,64*16)
        offset+=actor.vertices*64
        return ['pose'+index,{view,readback:true}]
    }))
    return session([{name:'actors',trigger:'display',slots:2,graph:graph.plan({
        id:{view:id,readback:true},color:{view:color,readback:true},...samples
    })}])
}
