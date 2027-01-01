import {Renderer} from '../../../authoring/renderer.js'
import {screen,velocity,resolve} from 'studio/shaders'
export function field(format:'rgba16-float'|'rg16-float'){
    const g=new Renderer()
    const size={width:1920,height:1080,layers:2,semantic:'data'} as const
    const vectors=g.image('vectors',{...size,format})
    const length=g.image('length',{...size,format:'r16-float'})
    const vertex=g.bind(screen,{},{})
    g.draw({name:'velocity',vertices:3,mask:3,vertex,fragment:g.bind(velocity,{},{}),colors:[{view:vectors}]})
    g.draw({name:'resolve',vertices:3,mask:3,vertex,fragment:g.bind(resolve,{vectors},{}),colors:[{view:length}]})
    return g.plan({vectors:{view:vectors,readback:true},length:{view:length,readback:true}})
}
