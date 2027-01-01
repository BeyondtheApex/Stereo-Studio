/** Include shaders/standard/output/shaders.json. The source is a device
 * image or a linked publication. Layer indices are relative to its view. */
import type {Renderer,View} from '../renderer.js'
import {planeTriangle,displayTriangle,displayPlane,displayLayer} from 'studio/shaders'
type Image=View<'image'>
interface Region {
    name:string
    source:Image
    destination:Image
    order?:readonly number[]
    viewport?:{x:number;y:number;width:number;height:number}
    load?:boolean
    opacity?:number
    blend?:boolean
}
export function compose(g:Renderer,r:Region){
    const {source,destination,name,viewport}=r
    const src=g.describe(source),dst=g.describe(destination)
    const colors=['linear','display']
    if(!colors.includes(src.semantic)||!colors.includes(dst.semantic)||src.samples!==1||dst.external)
        throw Error(name+' needs sampleable color and a writable color target')
    const order=r.order??Array.from({length:destination.count},(_,i)=>source.count===1?0:i)
    if(order.length!==destination.count||!order.length||order.length>32||
       !order.every(n=>Number.isInteger(n)&&n>=0&&n<source.count))
        throw Error(name+' invalid projection mapping')
    const opacity=r.opacity??1
    if(!(opacity>=0&&opacity<=1)||opacity<1&&!r.blend)throw Error(name+' invalid opacity')
    const transfer=src.semantic===dst.semantic?0:src.semantic==='linear'?1:2
    const vertex=source.count===1?g.bind(planeTriangle,{},{}):
        g.bind(displayTriangle,{order:g.buffer(name+'.layers',order.length*4,order)},{})
    const fragment=source.count===1?g.bind(displayPlane,{plane:source},{transfer,opacity}):
        g.bind(displayLayer,{layers:source},{transfer,opacity})
    g.draw({name,vertex,fragment,vertices:3,viewport,mask:order.length>1?2**order.length-1:0,
        colors:[{view:destination,load:r.load?'load':'clear',blend:r.blend?'alpha':'opaque'}]})
}
