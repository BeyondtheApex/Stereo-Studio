import {Renderer} from '../../../authoring/renderer.js'
import {runtimeVertex,runtimeFragment,fixedVertex,fixedFragment,higherBinding} from 'studio/shaders'

const g=new Renderer()
const shape={width:1,height:1,format:'rgba8-unorm',semantic:'linear'} as const
const first=g.image('first',{...shape,initial:[0xff00000b]})
const second=g.image('second',{...shape,initial:[0xff000016]})
const images=[first,second]
const shared=g.image('shared.color',shape),fixed=g.image('fixed.color',shape),extra=g.image('extra.color',shape)
const pages=g.table(images,{capacity:8,variable:3,partial:true,updateAfterBind:true})
g.draw({name:'shared',vertices:3,colors:[{view:shared}],
    vertex:g.bind(runtimeVertex,{pages},{}),fragment:g.bind(runtimeFragment,{pages},{})})
g.draw({name:'fixed',vertices:3,colors:[{view:fixed}],
    vertex:g.bind(fixedVertex,{pages:images},{}),fragment:g.bind(fixedFragment,{pages:images},{})})
g.draw({name:'extra',vertices:3,colors:[{view:extra}],
    vertex:g.bind(runtimeVertex,{pages:g.table(images,{capacity:2})},{}),
    fragment:g.bind(higherBinding,{higher:second},{})})
export default g.plan({shared:{view:shared,readback:true},fixed:{view:fixed,readback:true},
    extra:{view:extra,readback:true}})
