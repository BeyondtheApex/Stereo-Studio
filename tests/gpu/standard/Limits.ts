import {Renderer} from '../../../authoring/renderer.js'
import {seed,vertexMain,fragmentMain} from 'studio/shaders'

const g=new Renderer(),one=0x3f800000
const palette=g.buffer('palette',16,[one,0,one,one])
const shift=g.buffer('shift',16,[0,0,0,0])
const sharedRows=g.buffer('shared',16,[0,0,0,0])
const multiplier=g.buffer('multiplier',16,[one,one,one,one])
const source=g.image('source',{width:1,height:1,format:'rgba32-float',semantic:'linear'})
const output=g.image('color',{width:1,height:1,format:'rgba8-unorm',semantic:'linear'})
g.elements('seed',g.bind(seed,{paint:source,palette},{}),1)
g.draw({name:'paint',vertices:3,colors:[{view:output}],
    vertex:g.bind(vertexMain,{shift,sharedRows},{}),
    fragment:g.bind(fragmentMain,{palette,sharedRows,multiplier,source},{})})
export default g.plan({color:{view:output,readback:true}})
