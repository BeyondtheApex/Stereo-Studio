import type {Renderer} from '../../../authoring/renderer.js'

export function record(graph:Renderer){
    const src=graph.buffer('unwritten',16)
    const dest=graph.buffer('target',16)
    graph.copy('transfer',src,dest)
    return dest
}
