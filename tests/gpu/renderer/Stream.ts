import {Renderer,type VertexStream} from '../../../authoring/renderer.js'
import {streamVertex,streamPixel} from 'studio/shaders'
import {layout} from './interleaved.js'
const g=new Renderer()
const f=(x:number)=>new Uint32Array(new Float32Array([x]).buffer)[0]!
const words=[[-1,-1],[3,-1],[-1,3]].flatMap(([x,y])=>[f(x!),f(y!),42,0xffffffff,f(1),0,0,f(1)])
const source=g.buffer('source',128,[...new Array<number>(8).fill(0),...words])
const indices=g.buffer('indices',12,[1,2,3])
const stream:VertexStream={view:g.slice(source,32,96),...layout}
const image=g.image('target',{width:8,height:4,format:'rgba8-unorm',semantic:'linear'})
const vertex=g.bind(streamVertex,{},{}),fragment=g.bind(streamPixel,{},{})
g.draw({name:'indexed',vertex,fragment,stream,indices,vertexOffset:-1,vertices:3,
    viewport:{x:0,y:0,width:4,height:4},colors:[{view:image}]})
g.draw({name:'direct',vertex,fragment,stream:{...stream,view:source,attributes:[...stream.attributes].reverse()},
    firstVertex:1,vertices:3,viewport:{x:4,y:0,width:4,height:4},colors:[{view:image,load:'load'}]})
export default g.plan({image:{view:image,readback:true}})
