import {Renderer} from '../../../authoring/renderer.js'
import {launch,missRay,hitRay,inspect,screen,inspectDistance} from 'studio/shaders'

const g=new Renderer()
const surface=g.externalAcceleration('surface')
const lighting=g.externalAcceleration('lighting')
g.externalAcceleration('unused')
const query=g.buffer('query',64)
const direct=g.buffer('direct',64)
g.dispatch('inline',g.bind(inspect,{scene:surface,hits:query},{}),[1,1,1])
g.trace('launch',{generation:g.bind(launch,{scene:lighting,hits:direct},{}),
    misses:[g.bind(missRay,{},{})],hits:[{closest:g.bind(hitRay,{},{})}]},[4,1,1])
const depth=g.image('depth',{width:4,height:1,format:'r32-uint',semantic:'data'})
g.draw({name:'raster',vertex:g.bind(screen,{},{}),fragment:g.bind(inspectDistance,{scene:surface},{}),
    vertices:3,colors:[{view:depth}]})
export default g.plan({query:{view:query,readback:true},direct:{view:direct,readback:true},
    depth:{view:depth,readback:true}})
