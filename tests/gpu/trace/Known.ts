import {Renderer,type View} from '../../../authoring/renderer.js'
import {launch,missRay,hitRay,inspect,inspectPixel,screen,issueRays} from 'studio/shaders'

const g=new Renderer()
const triangle=new Float32Array([-1,-1,3,1,-1,3,0,1,3])
const vertices=g.buffer('triangle',36,[...new Uint32Array(triangle.buffer)])
const scene=g.acceleration('scene',[{positions:vertices,vertices:3,stride:12}],{mode:'fixed',instances:[
    {id:17,mask:1},{id:91,mask:2,transform:[1,0,0,4,0,1,0,0,0,0,1,0]}]})
const query=g.buffer('query',64)
const pixels=g.image('pixels',{width:4,height:1,format:'r32-uint',semantic:'data'})
const direct=g.buffer('direct',64)
const indirect=g.buffer('indirect',64,Array(16).fill(42))
const rejected=g.buffer('rejected',64,Array(16).fill(42))
const commands=g.buffer('commands',28)
g.dispatch('inline',g.bind(inspect,{scene,hits:query},{}),[1,1,1])
g.draw({name:'raster',vertex:g.bind(screen,{},{}),fragment:g.bind(inspectPixel,{scene},{}),
    vertices:3,colors:[{view:pixels}]})
function program(hits:View<'buffer'>){
    return {generation:g.bind(launch,{scene,hits},{}),misses:[g.bind(missRay,{},{})],hits:[{closest:g.bind(hitRay,{},{})}]}
}
g.trace('launch',program(direct),[4,1,1])
g.dispatch('issue',g.bind(issueRays,{commands},{}),[1,1,1])
g.trace('indirect',program(indirect),{indirect:g.slice(commands,4,12),limit:[4,1,1]})
g.trace('reject',program(rejected),{indirect:g.slice(commands,16,12),limit:[4,1,1]})
if(false){
    // @ts-expect-error Acceleration ports cannot take a raw buffer.
    g.bind(launch,{scene:vertices,hits:query},{})
    // @ts-expect-error A hierarchy cannot stand in for an image or a buffer.
    g.bind(launch,{scene,hits:scene},{})
    // @ts-expect-error The closest-hit and miss stage tags are distinct.
    g.trace('wrong',{...program(direct),hits:[{closest:g.bind(missRay,{},{})}]},[4,1,1])
}
export default g.plan({query:{view:query,readback:true},pixels:{view:pixels,readback:true},
    direct:{view:direct,readback:true},indirect:{view:indirect,readback:true},rejected:{view:rejected,readback:true}})
