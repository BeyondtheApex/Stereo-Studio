// This module is type-only. Each directive fails the SDK check if a bad call
// becomes valid. The scene imports it without adding anything to the graph.
import type {Renderer,MeshDraw,View} from '../../../../authoring/renderer.js'

export function reject(g:Renderer,m:MeshDraw,v:Parameters<Renderer['draw']>[0],color:View<'image'>){
    // @ts-expect-error The geometry stage must be a Mesh entry.
    g.drawMesh({...m,mesh:v.vertex})
    // @ts-expect-error Mesh and Task entry handles are not interchangeable.
    g.drawMesh({...m,task:m.mesh})
    // @ts-expect-error No fixed-function index buffer on a mesh launch.
    g.drawMesh({...m,indices:v.indices})
    // @ts-expect-error A grid has three axes.
    g.drawMesh({...m,groups:[1,1]})
    // @ts-expect-error Indirect input must be a buffer view.
    g.drawMesh({...m,indirect:color})
    // @ts-expect-error Ordinary draws still need a vertex program.
    g.draw({...v,vertex:m.mesh})
}
