import {Renderer} from '../../../authoring/renderer.js'
import {place,instances,stripe,identify} from 'studio/shaders'

const g=new Renderer()
const size={width:32,height:16,layers:2}
const color=g.image('color',{...size,format:'rgba8-unorm',semantic:'linear'})
const ids=g.image('ids',{...size,format:'r32-uint',semantic:'data'})
const z=g.image('z',{...size,format:'depth32-float',semantic:'depth'})
const transforms=g.buffer('transforms',48)
g.dispatch('place',g.bind(place,{generated:transforms},{}),[1,1,1])
const indices=g.buffer('indices',28,[77,0,1,2,2,1,3])
const fragment=g.bind(identify,{},{})
g.draw({name:'instances',vertex:g.bind(instances,{transforms},{}),fragment,
    mask:3,indices,firstVertex:1,vertices:6,firstInstance:1,instances:2,
    colors:[{view:color},{view:ids}],depth:{view:z}})
g.draw({name:'stripe',vertex:g.bind(stripe,{},{}),fragment,vertices:3,mask:3,
    viewport:{x:1,y:6,width:30,height:4},
    colors:[{view:color,load:'load'},{view:ids,load:'load'}],depth:{view:z,load:'load'}})
export default g.plan({image:{view:color,readback:true},ids:{view:ids,readback:true},depth:{view:z,readback:true}})
